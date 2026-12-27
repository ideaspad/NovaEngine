// NovaEngine LIB fixed quad shaders for iOS Metal (ADR-0031: iOS 15.0+, Apple3, MSL 2.4).
// Compile offline on macOS/Xcode 27+ with:
//   xcrun --sdk iphoneos metal -std=ios-metal2.4 -mios-version-min=15.0 -c quad_metal.metal -o quad_metal.air
//   xcrun --sdk iphoneos metal -mios-version-min=15.0 quad_metal.air -o quad_metal.metallib
//
// ABI contract:
//   - Vertex buffer 0 stride 48 bytes (nova::graphics::detail::Vertex):
//       attribute(0): float2 clipXY (offset 0)  -- Metal/D3D12 NDC from vertices.cpp
//       attribute(1): float2 pixel  (offset 8)  -- slice texel coordinate
//       attribute(2): float4 tint   (offset 16) -- RGBA tint * opacity
//       attribute(3): float4 bounds (offset 32) -- inclusive [minX, minY, maxX, maxY] texel clamp
//   - Fragment binding:
//       group 0, binding 0 -> texture(0) SampledTexture (no sampler required; uses exact texel read)
//   - Color output:
//       Logical RGBA float4; MetalDevice onscreen PSO targets BGRA8Unorm via attachment conversion.

#include <metal_stdlib>

using namespace metal;

struct QuadVertex {
    float2 clipXY [[attribute(0)]];
    float2 pixel [[attribute(1)]];
    float4 tint [[attribute(2)]];
    float4 bounds [[attribute(3)]];
};

struct QuadVaryings {
    float4 position [[position]];
    float2 pixel;
    float4 tint;
    float4 bounds [[flat]];
};

vertex QuadVaryings vs(QuadVertex in [[stage_in]]) {
    QuadVaryings out;
    // vertices.cpp emits top-left NDC: clipX in [-1, 1] left->right, clipY in [1, -1] top->bottom.
    out.position = float4(in.clipXY, 0.0f, 1.0f);
    out.pixel = in.pixel;
    out.tint = in.tint;
    out.bounds = in.bounds;
    return out;
}

fragment float4 ps(QuadVaryings in [[stage_in]],
                   texture2d<float, access::sample> uTexture [[texture(0)]]) {
    float2 texel = clamp(floor(in.pixel), in.bounds.xy, in.bounds.zw);
    return uTexture.read(uint2(texel), 0) * in.tint;
}
