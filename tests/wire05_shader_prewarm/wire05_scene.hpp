#pragma once

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "commands/command_encoder.hpp"
#include "core/pipeline_cache.hpp"
#include "device/device_base.hpp"
#include "memory/allocator.hpp"
#include "packed_assets.hpp"
#include "shader/shader.hpp"
#include "text/string_view.hpp"

namespace nova::wire05_shader_prewarm {

inline constexpr uint32_t kWidth = 256u;
inline constexpr uint32_t kHeight = 256u;
inline constexpr uint32_t kImageBytes = kWidth * kHeight * 4u;
inline constexpr uint32_t kAtlasWidth = 64u;
inline constexpr uint32_t kAtlasHeight = 64u;
inline constexpr uint32_t kPipelineCount = 5u;
inline constexpr uint32_t kVariantCount = 8u;
inline constexpr uint32_t kCaptureCount = 5u; // 0=cold, 1=warm, 2=rebuilt_driver, 3=rebuilt_build, 4=retry

inline uint8_t gImages[kCaptureCount][kImageBytes]{};
inline HeapAllocator gHeap;

struct FrameUniform {
    float projection[16];
    float tint0[4];
    float tint1[4];
};
static_assert(sizeof(FrameUniform) == 96u, "FrameUniform must match std140 Frame layout (96 bytes)");

struct SceneVertex {
    float pos[3];
    float uv[2];
    float color[4];
};
static_assert(sizeof(SceneVertex) == 36u, "SceneVertex must match Vertex layout (36 bytes)");

struct PipelineSpec {
    const char* name;
    const char* vsKey;
    const char* fsKey;
    shader::WarmupTier tier;
    bool blendEnabled;
    rhi::BlendFactor srcColor;
    rhi::BlendFactor dstColor;
    rhi::BlendFactor srcAlpha;
    rhi::BlendFactor dstAlpha;
    uint32_t firstVertex;
    uint32_t vertexCount;
};

struct PhaseTiming {
    double prewarmUs = 0.0;
    double shaderAcquireUs = 0.0;
    double pipelineCreateUs = 0.0;
    double drawSubmitUs = 0.0;
    double firstFrameUs = 0.0;
    uint32_t newModules = 0u;
    uint32_t newPipelines = 0u;
    uint32_t cacheHits = 0u;
};

using NowUsFn = double (*)() noexcept;

inline bool CheckResult(Result<void> result, const char* context) noexcept {
    if (result.IsOk()) {
        return true;
    }
    const Error& err = result.GetError();
    printf("error context=%s code=%u position=%u msg=%.*s\n", context, static_cast<unsigned>(err.code), err.position,
           static_cast<int>(err.message.Size()), err.message.Data());
    return false;
}

inline bool CheckDeviceClean(rhi::DeviceBase& device, const char* phase) noexcept {
    const size_t live = device.LiveBufferCount() + device.LiveTextureCount() + device.LiveTextureViewCount() +
                        device.LiveSamplerCount() + device.LiveShaderCount() + device.LiveBindGroupCount() +
                        device.LiveBindGroupLayoutCount() + device.LivePipelineLayoutCount() +
                        device.LiveRenderPipelineCount() + device.LiveFenceCount() + device.LiveSwapchainCount();
    const size_t pending = device.PendingDeferredCount();
    printf("device_clean phase=%s live=%llu pending=%llu\n", phase, static_cast<unsigned long long>(live),
           static_cast<unsigned long long>(pending));
    return live == 0u && pending == 0u;
}

inline bool CheckHeapClean() noexcept {
    printf("leaks=%llu bytes=%llu invalid=%llu\n", static_cast<unsigned long long>(gHeap.ActiveCount()),
           static_cast<unsigned long long>(gHeap.ActiveBytes()),
           static_cast<unsigned long long>(gHeap.InvalidDeallocationCount()));
    return gHeap.ActiveCount() == 0u && gHeap.ActiveBytes() == 0u && gHeap.InvalidDeallocationCount() == 0u;
}

template <class T>
inline Result<void> TakeHandle(Result<T> res, T& out) noexcept {
    if (res.IsErr()) {
        return res.GetError();
    }
    out = res.Value();
    return Result<void>::Success();
}

// 64x64 RGBA8Unorm procedural atlas sampled with FilterMode::Nearest (4 vertically-symmetric columns):
//   Col 0 [0..16) : solid (80, 48, 64, 255) for sprite_base (BRIGHT=1)
//   Col 1 [16..32): SDF mask (centered [20..28, 16..48) R=255, border R=0) for sdf_text
//   Col 2 [32..48): solid (200, 120, 40, 255) for rmlui
//   Col 3 [48..64): solid (64, 80, 40, 255) for sprite_bright2 (x2) & sprite_bright3 (x3)
inline void BuildAtlasPixels(uint8_t* outRgba) noexcept {
    for (uint32_t y = 0u; y < kAtlasHeight; ++y) {
        for (uint32_t x = 0u; x < kAtlasWidth; ++x) {
            uint8_t r = 0u;
            uint8_t g = 0u;
            uint8_t b = 0u;
            uint8_t a = 255u;
            if (x < 16u) {
                r = 80u;
                g = 48u;
                b = 64u;
            } else if (x < 32u) {
                const bool inside = (x >= 20u && x < 28u && y >= 16u && y < 48u);
                const uint8_t sdf = inside ? 255u : 0u;
                r = sdf;
                g = sdf;
                b = sdf;
            } else if (x < 48u) {
                r = 200u;
                g = 120u;
                b = 40u;
            } else {
                r = 64u;
                g = 80u;
                b = 40u;
            }
            const size_t idx = (static_cast<size_t>(y) * kAtlasWidth + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = a;
        }
    }
}

inline void EmitQuad(SceneVertex* dst, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                     float r, float g, float b, float a) noexcept {
    const SceneVertex tl{{x0, y0, 0.0f}, {u0, v0}, {r, g, b, a}};
    const SceneVertex tr{{x1, y0, 0.0f}, {u1, v0}, {r, g, b, a}};
    const SceneVertex br{{x1, y1, 0.0f}, {u1, v1}, {r, g, b, a}};
    const SceneVertex bl{{x0, y1, 0.0f}, {u0, v1}, {r, g, b, a}};
    dst[0] = tl;
    dst[1] = tr;
    dst[2] = br;
    dst[3] = tl;
    dst[4] = br;
    dst[5] = bl;
}

inline void BuildSceneVertices(SceneVertex (&verts)[kPipelineCount * 6u]) noexcept {
    // WebGL2Device (top-left readback) maps NDC +Y to top of image and NDC -Y to bottom of image.
    // Pipeline 0: sprite_base -> TL quadrant [-0.90..-0.08, +0.08..+0.90]
    EmitQuad(&verts[0], -0.90f, 0.08f, -0.08f, 0.90f, 0.04f, 0.10f, 0.21f, 0.90f, 1.0f, 1.0f, 1.0f, 1.0f);
    // Pipeline 1: sdf_text -> TR quadrant [+0.08..+0.90, +0.08..+0.90]
    EmitQuad(&verts[6], 0.08f, 0.08f, 0.90f, 0.90f, 0.25f, 0.00f, 0.50f, 1.00f, 32.0f / 255.0f, 224.0f / 255.0f,
             192.0f / 255.0f, 1.0f);
    // Pipeline 2: rmlui -> BL quadrant [-0.90..-0.08, -0.90..-0.08]
    EmitQuad(&verts[12], -0.90f, -0.90f, -0.08f, -0.08f, 0.54f, 0.10f, 0.71f, 0.90f, 1.0f, 0.5f, 0.5f, 1.0f);
    // Pipeline 3: sprite_bright2 -> BR-top [+0.08..+0.90, -0.45..-0.08]
    EmitQuad(&verts[18], 0.08f, -0.45f, 0.90f, -0.08f, 0.79f, 0.10f, 0.96f, 0.90f, 1.0f, 1.0f, 1.0f, 1.0f);
    // Pipeline 4: sprite_bright3 -> BR-bottom [+0.08..+0.90, -0.90..-0.53]
    EmitQuad(&verts[24], 0.08f, -0.90f, 0.90f, -0.53f, 0.79f, 0.10f, 0.96f, 0.90f, 1.0f, 1.0f, 1.0f, 1.0f);
}

inline void BuildPipelineSpecs(PipelineSpec (&specs)[kPipelineCount]) noexcept {
    specs[0] = {"sprite_base",    kKeySpriteVs,  kKeySpriteFsBase,    shader::WarmupTier::Bootstrap, false,
                rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendFactor::Zero, 0u, 6u};
    specs[1] = {"sdf_text",       kKeySdfTextVs, kKeySdfTextFsBase,   shader::WarmupTier::Bootstrap, true,
                rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One,
                rhi::BlendFactor::OneMinusSrcAlpha, 6u, 6u};
    specs[2] = {"rmlui",          kKeyRmluiVs,   kKeyRmluiFsBase,     shader::WarmupTier::Scene,     true,
                rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One,
                rhi::BlendFactor::OneMinusSrcAlpha, 12u, 6u};
    specs[3] = {"sprite_bright2", kKeySpriteVs,  kKeySpriteFsBright2, shader::WarmupTier::Scene,     false,
                rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendFactor::Zero, 18u, 6u};
    specs[4] = {"sprite_bright3", kKeySpriteVs,  kKeySpriteFsBright3, shader::WarmupTier::Optional,  false,
                rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendFactor::Zero, 24u, 6u};
}

inline Result<void> UploadTextureData(rhi::IDevice& device, AllocatorContext alloc, rhi::TextureHandle texture,
                                      uint32_t width, uint32_t height, Span<const uint8_t> pixels) noexcept {
    rhi::BufferDesc bd{};
    bd.label = StringView("Wire05.TexUpload");
    bd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::CPUToGPU;
    bd.size = pixels.Size();
    rhi::BufferHandle staging{};
    Result<void> step = TakeHandle(device.CreateBuffer(bd), staging);
    if (step.IsErr()) {
        return step;
    }
    step = device.WriteBuffer(staging, 0u, pixels);
    if (step.IsOk()) {
        rhi::CommandEncoder enc;
        step = enc.Initialize(device, alloc, {});
        if (step.IsOk()) {
            rhi::BufferTextureCopy copy{};
            copy.buffer = staging;
            copy.bufferOffset = 0u;
            copy.bytesPerRow = width * 4u;
            copy.rowsPerImage = height;
            copy.texture = texture;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = rhi::Origin3D{0u, 0u, 0u};
            copy.extent = rhi::Extent3D{width, height, 1u};
            step = enc.CopyBufferToTexture(copy);
        }
        if (step.IsOk()) {
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            if (cmd.IsErr()) {
                step = cmd.GetError();
            } else {
                Result<rhi::SubmissionToken> sub = device.Submit(cmd.Value());
                if (sub.IsErr()) {
                    step = sub.GetError();
                } else {
                    step = device.WaitIdle();
                }
            }
        } else {
            enc.Abort();
        }
    }
    const Result<void> destroyed = device.DestroyBuffer(staging);
    const Result<void> waited = device.WaitIdle();
    device.CollectGarbage();
    if (step.IsErr()) {
        return step;
    }
    if (destroyed.IsErr()) {
        return destroyed;
    }
    return waited;
}

struct SharedGpuState {
    rhi::IDevice* device = nullptr;
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::TextureHandle atlasTex{};
    rhi::TextureViewHandle atlasView{};
    rhi::SamplerHandle sampler{};
    rhi::BufferHandle uboBuf{};
    rhi::BufferHandle vertBuf{};
    rhi::BindGroupLayoutHandle bgl0{};
    rhi::BindGroupLayoutHandle bgl1{};
    rhi::BindGroupLayoutHandle bgl2{};
    rhi::BindGroupHandle bg0{};
    rhi::BindGroupHandle bg1{};
    rhi::BindGroupHandle bg2{};
    rhi::PipelineLayoutHandle pipelineLayout{};

    Result<void> Create(rhi::IDevice& dev, AllocatorContext alloc) noexcept {
        device = &dev;
        Result<void> step = Result<void>::Success();

        auto makeTex = [&](const char* label, uint32_t w, uint32_t h, rhi::TextureUsage usage,
                           rhi::TextureHandle& outT, rhi::TextureViewHandle& outV) -> Result<void> {
            rhi::TextureDesc td{};
            td.label = StringView(label);
            td.dimension = rhi::TextureDimension::Dim2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = rhi::Extent3D{w, h, 1u};
            td.mipLevels = 1u;
            td.usage = usage;
            Result<void> r = TakeHandle(dev.CreateTexture(td), outT);
            if (r.IsErr()) {
                return r;
            }
            rhi::TextureViewDesc tvd{};
            tvd.label = StringView(label);
            return TakeHandle(dev.CreateTextureView(outT, tvd), outV);
        };

        step = makeTex("Wire05.Color", kWidth, kHeight,
                       rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc, colorTex, colorView);
        if (step.IsOk()) {
            step = makeTex("Wire05.Atlas", kAtlasWidth, kAtlasHeight,
                           rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, atlasTex, atlasView);
        }
        if (step.IsOk()) {
            uint8_t atlasPixels[kAtlasWidth * kAtlasHeight * 4u];
            BuildAtlasPixels(atlasPixels);
            step = UploadTextureData(dev, alloc, atlasTex, kAtlasWidth, kAtlasHeight,
                                     Span<const uint8_t>(atlasPixels, sizeof(atlasPixels)));
        }
        if (step.IsOk()) {
            rhi::SamplerDesc sd{};
            sd.label = StringView("Wire05.Nearest");
            sd.magFilter = rhi::FilterMode::Nearest;
            sd.minFilter = rhi::FilterMode::Nearest;
            sd.mipmapFilter = rhi::FilterMode::Nearest;
            step = TakeHandle(dev.CreateSampler(sd), sampler);
        }
        if (step.IsOk()) {
            rhi::BufferDesc uboDesc{};
            uboDesc.label = StringView("Wire05.FrameUbo");
            uboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            uboDesc.memory = rhi::MemoryType::CPUToGPU;
            uboDesc.size = sizeof(FrameUniform);
            step = TakeHandle(dev.CreateBuffer(uboDesc), uboBuf);
        }
        if (step.IsOk()) {
            FrameUniform frame{};
            frame.projection[0] = 1.0f;
            frame.projection[5] = 1.0f;
            frame.projection[10] = 1.0f;
            frame.projection[15] = 1.0f;
            frame.tint0[0] = 1.0f;
            frame.tint0[1] = 1.0f;
            frame.tint0[2] = 1.0f;
            frame.tint0[3] = 1.0f;
            frame.tint1[0] = 1.0f;
            frame.tint1[1] = 1.0f;
            frame.tint1[2] = 1.0f;
            frame.tint1[3] = 1.0f;
            step = dev.WriteBuffer(uboBuf, 0u,
                                   Span<const uint8_t>(reinterpret_cast<const uint8_t*>(&frame), sizeof(frame)));
        }
        if (step.IsOk()) {
            rhi::BufferDesc vbDesc{};
            vbDesc.label = StringView("Wire05.Vertices");
            vbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
            vbDesc.memory = rhi::MemoryType::CPUToGPU;
            vbDesc.size = sizeof(SceneVertex) * kPipelineCount * 6u;
            step = TakeHandle(dev.CreateBuffer(vbDesc), vertBuf);
        }
        if (step.IsOk()) {
            SceneVertex verts[kPipelineCount * 6u]{};
            BuildSceneVertices(verts);
            step = dev.WriteBuffer(vertBuf, 0u,
                                   Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts), sizeof(verts)));
        }

        if (step.IsOk()) {
            const rhi::BindingLayoutEntry e0[1] = {
                {0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex, 1u},
            };
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Wire05.BGL0"), 0u, Span<const rhi::BindingLayoutEntry>(e0, 1u)}),
                bgl0);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Wire05.BGL1"), 1u, Span<const rhi::BindingLayoutEntry>()}),
                bgl1);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry e2[2] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Wire05.BGL2"), 2u, Span<const rhi::BindingLayoutEntry>(e2, 2u)}),
                bgl2);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry g0[1] = {
                {0u, rhi::BindGroupResource::FromBuffer(uboBuf, 0u, sizeof(FrameUniform))},
            };
            step = TakeHandle(dev.CreateBindGroup({StringView("Wire05.BG0"), bgl0,
                                                   Span<const rhi::BindGroupEntry>(g0, 1u)}),
                              bg0);
        }
        if (step.IsOk()) {
            step = TakeHandle(dev.CreateBindGroup({StringView("Wire05.BG1"), bgl1, Span<const rhi::BindGroupEntry>()}),
                              bg1);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry g2[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(atlasView)},
                {1u, rhi::BindGroupResource::FromSampler(sampler)},
            };
            step = TakeHandle(dev.CreateBindGroup({StringView("Wire05.BG2"), bgl2,
                                                   Span<const rhi::BindGroupEntry>(g2, 2u)}),
                              bg2);
        }
        if (step.IsOk()) {
            const rhi::BindGroupLayoutHandle layouts[3] = {bgl0, bgl1, bgl2};
            step = TakeHandle(dev.CreatePipelineLayout({StringView("Wire05.PL"),
                                                        Span<const rhi::BindGroupLayoutHandle>(layouts, 3u)}),
                              pipelineLayout);
        }
        return step;
    }

    void Destroy() noexcept {
        if (device == nullptr) {
            return;
        }
        if (pipelineLayout) {
            (void)device->DestroyPipelineLayout(pipelineLayout);
            pipelineLayout = {};
        }
        if (bg2) {
            (void)device->DestroyBindGroup(bg2);
            bg2 = {};
        }
        if (bg1) {
            (void)device->DestroyBindGroup(bg1);
            bg1 = {};
        }
        if (bg0) {
            (void)device->DestroyBindGroup(bg0);
            bg0 = {};
        }
        if (bgl2) {
            (void)device->DestroyBindGroupLayout(bgl2);
            bgl2 = {};
        }
        if (bgl1) {
            (void)device->DestroyBindGroupLayout(bgl1);
            bgl1 = {};
        }
        if (bgl0) {
            (void)device->DestroyBindGroupLayout(bgl0);
            bgl0 = {};
        }
        if (vertBuf) {
            (void)device->DestroyBuffer(vertBuf);
            vertBuf = {};
        }
        if (uboBuf) {
            (void)device->DestroyBuffer(uboBuf);
            uboBuf = {};
        }
        if (sampler) {
            (void)device->DestroySampler(sampler);
            sampler = {};
        }
        if (atlasView) {
            (void)device->DestroyTextureView(atlasView);
            atlasView = {};
        }
        if (atlasTex) {
            (void)device->DestroyTexture(atlasTex);
            atlasTex = {};
        }
        if (colorView) {
            (void)device->DestroyTextureView(colorView);
            colorView = {};
        }
        if (colorTex) {
            (void)device->DestroyTexture(colorTex);
            colorTex = {};
        }
        (void)device->WaitIdle();
        device->CollectGarbage();
        device = nullptr;
    }
};

struct PipelineCache {
    mutable render::PipelineCache coreCache;
    rhi::RenderPipelineHandle handles[kPipelineCount]{};
    uint32_t creations = 0;
    char descriptions[kPipelineCount][384]{};
    shader::PipelineLookup rows[kPipelineCount]{};
    shader::WarmupPipelineIndex lookup;
    uint32_t resolved[kPipelineCount]{};
    bool ready = false;

    // All other RHI fields are fixed by this fixture. Never hash native struct padding.
    static shader::PipelineLookup Describe(const PipelineSpec& spec, char (&bytes)[384]) noexcept {
        const int n = snprintf(bytes, sizeof(bytes), "Canvas2D|%s|%s|SceneVertex36|FrameDraw|RGBA8|direct|1|"
                               "triangles|none|ccw|no-depth|mask15|add|%u,%u,%u,%u,%u",
                               spec.vsKey, spec.fsKey, static_cast<unsigned>(spec.blendEnabled),
                               static_cast<unsigned>(spec.srcColor), static_cast<unsigned>(spec.dstColor),
                               static_cast<unsigned>(spec.srcAlpha), static_cast<unsigned>(spec.dstAlpha));
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(bytes)) {
            return {};
        }
        const shader::Digest32 hash = shader::ComputeSha256(bytes, static_cast<size_t>(n));
        shader::PipelineLookup row{};
        memcpy(&row.low, hash.bytes, 8u);
        memcpy(&row.high, hash.bytes + 8u, 8u);
        row.canonical = StringView(bytes, static_cast<size_t>(n));
        return row;
    }

    void DestroyAll(rhi::IDevice& dev) noexcept {
        ready = false;
        lookup.Reset();
        if (coreCache.IsInitialized()) {
            coreCache.DestroyAllPipelines();
        }
        for (uint32_t i = 0u; i < kPipelineCount; ++i) {
            handles[i] = {};
        }
        (void)dev.WaitIdle();
        dev.CollectGarbage();
    }

    Result<void> CreatePipelineForSpec(rhi::IDevice& dev, rhi::PipelineLayoutHandle layout,
                                       rhi::ShaderModuleHandle vs, rhi::ShaderModuleHandle fs,
                                       const PipelineSpec& spec, uint32_t index) noexcept {
        if (!coreCache.IsInitialized()) {
            Result<void> initRes = coreCache.Initialize(gHeap.Context(), dev);
            if (initRes.IsErr()) {
                return initRes;
            }
        }
        const rhi::VertexBufferLayout vbLayout[1] = {
            {0u, sizeof(SceneVertex), false},
        };
        const rhi::VertexAttribute attrs[3] = {
            {0u, 0u, rhi::VertexFormat::Float32x3, static_cast<uint32_t>(offsetof(SceneVertex, pos))},
            {1u, 0u, rhi::VertexFormat::Float32x2, static_cast<uint32_t>(offsetof(SceneVertex, uv))},
            {2u, 0u, rhi::VertexFormat::Float32x4, static_cast<uint32_t>(offsetof(SceneVertex, color))},
        };
        rhi::ColorTargetState colorTarget{};
        colorTarget.format = rhi::Format::RGBA8Unorm;
        colorTarget.writeMask = 0xFu;
        colorTarget.blend.enabled = spec.blendEnabled;
        colorTarget.blend.color = {spec.srcColor, spec.dstColor, rhi::BlendOp::Add};
        colorTarget.blend.alpha = {spec.srcAlpha, spec.dstAlpha, rhi::BlendOp::Add};

        rhi::RenderPipelineDesc desc{};
        desc.label = StringView(spec.name);
        desc.layout = layout;
        desc.vertexShader = vs;
        desc.fragmentShader = fs;
        desc.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(vbLayout, 1u);
        desc.vertexLayout.attributes = Span<const rhi::VertexAttribute>(attrs, 3u);
        desc.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        desc.primitive.cullMode = rhi::CullMode::None;
        desc.primitive.frontFace = rhi::FrontFace::CounterClockwise;
        desc.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1u);
        desc.depthStencil.format = rhi::Format::Undefined;
        desc.depthStencil.depthWriteEnabled = false;
        desc.sampleCount = 1u;

        Result<render::PipelineAcquireResult> acquired = coreCache.GetOrCreateEx(render::ShaderDomain::Canvas2D, desc);
        if (acquired.IsErr()) {
            return acquired.GetError();
        }
        handles[index] = acquired.Value().handle;
        if (!acquired.Value().fromCache) {
            ++creations;
        }
        rows[index] = Describe(spec, descriptions[index]);
        if (index + 1u == kPipelineCount) {
            Result<void> built = lookup.Build(gHeap.Context(), {rows, kPipelineCount}, dev.GetEpoch());
            if (built.IsErr()) {
                return built;
            }
            for (uint32_t i = 0; i < kPipelineCount; ++i) {
                const Result<uint32_t> slot = lookup.Find(rows[i], dev.GetEpoch());
                if (slot.IsErr() || !handles[slot.Value()]) {
                    return Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("incomplete pipeline batch"), i};
                }
                resolved[i] = slot.Value();
            }
            ready = true;
        }
        return Result<void>::Success();
    }
};

inline shader::ShaderLibraryConfig MakeRuntimeConfig(rhi::BackendType backend) noexcept {
    shader::ShaderLibraryConfig cfg{};
    cfg.targetBackend = backend;
    cfg.diskCacheIdentity.gpuVendorId = kRuntimeGpuVendorId;
    cfg.diskCacheIdentity.deviceId = kRuntimeDeviceId;
    cfg.diskCacheIdentity.driverVersion = StringView(kRuntimeDriverVersion);
    cfg.diskCacheIdentity.backendType = backend;
    cfg.diskCacheIdentity.engineCacheVersion = kRuntimeEngineCacheVersion;
    cfg.diskCacheIdentity.buildId = StringView(kRuntimeBuildId);
    cfg.missingPolicy = shader::MissingVariantPolicy::StrictFail;
    cfg.verifyPayloadDigestOnLoad = true;
    return cfg;
}

inline Result<void> DrawAllPipelines(rhi::IDevice& dev, AllocatorContext alloc, const SharedGpuState& gpu,
                                     const PipelineCache& cache, const PipelineSpec (&specs)[kPipelineCount]) noexcept {
    rhi::CommandEncoder enc;
    Result<void> step = enc.Initialize(dev, alloc, {});
    if (step.IsErr()) {
        return step;
    }

    rhi::RenderPassColorAttachment color{};
    color.view = gpu.colorView;
    color.loadOp = rhi::LoadOp::Clear;
    color.storeOp = rhi::StoreOp::Store;
    color.clearValue = rhi::ColorF{16.0f / 255.0f, 24.0f / 255.0f, 36.0f / 255.0f, 1.0f};

    rhi::RenderPassDesc rp{};
    rp.label = StringView("Wire05.MainPass");
    rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&color, 1u);

    step = enc.BeginRenderPass(rp);
    if (step.IsOk()) {
        step = enc.SetViewport(rhi::ViewportRect{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight), 0.0f, 1.0f});
    }
    if (step.IsOk()) {
        step = enc.SetScissor(rhi::Rect2D{0, 0, kWidth, kHeight});
    }
    if (step.IsOk()) {
        step = enc.SetVertexBuffer(0u, gpu.vertBuf, 0u);
    }
    if (!cache.ready) {
        enc.Abort();
        return Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("unpublished pipeline batch"), 0};
    }
    for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
        const rhi::RenderPipelineHandle pipeHandle = cache.handles[cache.resolved[i]];
        step = enc.SetPipeline(pipeHandle);
        if (step.IsOk()) {
            cache.coreCache.RecordPipelineBound(pipeHandle, 1u);
            step = enc.SetBindGroup(0u, gpu.bg0);
        }
        if (step.IsOk()) {
            step = enc.SetBindGroup(1u, gpu.bg1);
        }
        if (step.IsOk()) {
            step = enc.SetBindGroup(2u, gpu.bg2);
        }
        if (step.IsOk()) {
            step = enc.Draw(specs[i].vertexCount, 1u, specs[i].firstVertex, 0u);
            if (step.IsOk()) {
                cache.coreCache.RecordPipelineFirstDraw(pipeHandle, 1u, 0.0);
            }
        }
    }
    if (step.IsOk()) {
        step = enc.EndRenderPass();
    }
    if (step.IsErr()) {
        enc.Abort();
        return step;
    }
    Result<rhi::CommandBuffer> cmd = enc.Finish();
    if (cmd.IsErr()) {
        return cmd.GetError();
    }
    Result<rhi::SubmissionToken> sub = dev.Submit(cmd.Value());
    if (sub.IsErr()) {
        return sub.GetError();
    }
    return dev.WaitIdle();
}

template <class DeviceT, class ReadbackFn>
inline Result<void> CheckTailDraw(DeviceT& dev, AllocatorContext alloc, const SharedGpuState& gpu,
                                  const PipelineCache& cache, const PipelineSpec (&specs)[kPipelineCount],
                                  shader::ShaderLibrary& library, uint32_t image, ReadbackFn readback) noexcept {
    static uint8_t tail[kImageBytes];
    const uint64_t hits = library.Stats().cacheHits;
    const uint64_t modules = library.Stats().modulesCreated;
    const uint32_t pipelines = cache.creations;
    for (uint32_t i = 0; i < kPipelineCount; ++i) {
        const Result<uint32_t> slot = cache.lookup.Find(cache.rows[i], dev.GetEpoch());
        if (slot.IsErr() || slot.Value() != i ||
            library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex).IsErr() ||
            library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment).IsErr()) {
            return Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("tail lookup failed"), i};
        }
    }
    Result<void> step = DrawAllPipelines(dev, alloc, gpu, cache, specs);
    if (step.IsOk()) {
        step = readback(dev, gpu.colorTex, Span<uint8_t>(tail, kImageBytes));
    }
    if (step.IsOk()) {
        printf("tail_draw image=%u hits=%u newModules=%u newPipelines=%u pixelDiff=%u indexBytes=%u\n",
               image, static_cast<unsigned>(library.Stats().cacheHits - hits),
               static_cast<unsigned>(library.Stats().modulesCreated - modules), cache.creations - pipelines,
               memcmp(tail, gImages[image], kImageBytes) ? 1u : 0u, static_cast<unsigned>(cache.lookup.IndexBytes()));
    }
    return step;
}

template <size_t N>
inline StringView ManifestText(const uint8_t (&bytes)[N]) noexcept {
    return StringView(reinterpret_cast<const char*>(bytes), N - 1u);
}

inline Result<void> CheckRejectedContent(AllocatorContext alloc, shader::ShaderLibrary& library,
                                         const PipelineCache& cache, const PipelineSpec (&specs)[kPipelineCount]) noexcept {
    const StringView bad[] = {ManifestText(kBadFragment), ManifestText(kBadDirection), ManifestText(kBadLayout),
                              ManifestText(kBadStage), ManifestText(kBadReflection)};
    for (StringView json : bad) {
        shader::WarmupManifest candidate;
        Result<void> loaded = candidate.LoadFromJson(alloc, json);
        if (loaded.IsErr()) {
            return loaded;
        }
        shader::WarmupReport report{};
        if (library.WarmupFromManifest(candidate, shader::WarmupTier::Scene, &report).Code() !=
                ErrorCode::IncompatibleContent || report.succeeded || report.failed != 1u ||
                library.CachedModuleCount() != kVariantCount) {
            return Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("wrong content accepted"), 0};
        }
    }
    for (uint32_t i = 1; i <= 2; ++i) {
        PipelineSpec changed = specs[i];
        changed.srcColor = specs[3u - i].srcColor;
        char bytes[384]{};
        shader::PipelineLookup query = PipelineCache::Describe(changed, bytes);
        // Force identical 128-bit keys so only a full description check can reject the swap.
        query.low = cache.rows[i].low;
        query.high = cache.rows[i].high;
        if (cache.lookup.Find(query, library.DeviceEpoch()).Code() != ErrorCode::NotFound) {
            return Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("wrong blend accepted"), i};
        }
    }
    printf("content_rejected cases=5 blendRejected=2\n");
    return Result<void>::Success();
}

// Helper: run one clean cold first frame (fresh ShaderLibrary + fresh PipelineCache) on an active SharedGpuState.
template <class DeviceT, class ReadbackFn>
inline Result<void> RunSingleColdTrial(DeviceT& dev, AllocatorContext alloc, const SharedGpuState& gpu,
                                       const PipelineSpec (&specs)[kPipelineCount], NowUsFn nowUs, uint32_t trial,
                                       bool logMount, uint8_t* captureDst, ReadbackFn readback) noexcept {
    PipelineCache cache;
    shader::ShaderLibrary library;
    Result<void> step = library.Initialize(alloc, dev, MakeRuntimeConfig(dev.GetBackendType()));
    if (step.IsOk()) {
        Result<shader::MountReport> mr = library.MountBundle(PackedFullBundle());
        if (mr.IsErr()) {
            step = mr.GetError();
        } else {
            if (logMount) {
                char sha[65]{};
                shader::FormatDigestHex(mr.Value().bundleSha256, sha);
                printf("bundle_mount phase=cold total=%llu accepted=%llu filtered=%llu sha256=%s\n",
                       static_cast<unsigned long long>(mr.Value().totalInBundle),
                       static_cast<unsigned long long>(mr.Value().acceptedForTarget),
                       static_cast<unsigned long long>(mr.Value().filteredOutOtherBackends), sha);
            }
            if (mr.Value().acceptedForTarget != kVariantCount) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("unexpected accepted variant count"), 1u};
            }
        }
    }

    PhaseTiming timing{};
    if (step.IsOk()) {
        const uint32_t psoBefore = cache.creations;
        const uint64_t modBefore = library.Stats().modulesCreated;
        const uint64_t hitsBefore = library.Stats().cacheHits;
        const double frameStart = nowUs();

        for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
            const double tAcq0 = nowUs();
            Result<shader::AcquiredShader> vs =
                library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
            if (vs.IsErr()) {
                step = vs.GetError();
                break;
            }
            Result<shader::AcquiredShader> fs =
                library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
            const double tAcq1 = nowUs();
            timing.shaderAcquireUs += (tAcq1 - tAcq0);
            if (fs.IsErr()) {
                step = fs.GetError();
                break;
            }
            const double tPso0 = nowUs();
            step = cache.CreatePipelineForSpec(dev, gpu.pipelineLayout, vs.Value().handle, fs.Value().handle, specs[i],
                                               i);
            const double tPso1 = nowUs();
            timing.pipelineCreateUs += (tPso1 - tPso0);
            if (step.IsOk()) {
                timing.newPipelines = cache.creations - psoBefore;
            }
        }

        if (step.IsOk()) {
            const double tDraw0 = nowUs();
            step = DrawAllPipelines(dev, alloc, gpu, cache, specs);
            const double tDraw1 = nowUs();
            timing.drawSubmitUs = tDraw1 - tDraw0;
        }
        const double frameEnd = nowUs();
        timing.firstFrameUs = frameEnd - frameStart;
        timing.newModules = static_cast<uint32_t>(library.Stats().modulesCreated - modBefore);
        timing.cacheHits = static_cast<uint32_t>(library.Stats().cacheHits - hitsBefore);

        printf("first_frame mode=cold trial=%u prewarmUs=%.3f shaderAcquireUs=%.3f pipelineCreateUs=%.3f "
               "drawSubmitUs=%.3f firstFrameUs=%.3f newModules=%u newPipelines=%u cacheHits=%u liveModules=%llu\n",
               trial, timing.prewarmUs, timing.shaderAcquireUs, timing.pipelineCreateUs, timing.drawSubmitUs,
               timing.firstFrameUs, timing.newModules, timing.newPipelines, timing.cacheHits,
               static_cast<unsigned long long>(library.Stats().liveModules));
    }

    if (step.IsOk() && captureDst != nullptr) {
        step = readback(dev, gpu.colorTex, Span<uint8_t>(captureDst, kImageBytes));
    }

    cache.DestroyAll(dev);
    library.Shutdown();
    (void)dev.WaitIdle();
    dev.CollectGarbage();
    return step;
}

// The config deliberately repeats the packaged GPU fields. This tests that a
// physical backend cannot use these untrusted values in place of its own ID.
inline bool CheckInitialWarmup(const rhi::IDevice& dev, const shader::WarmupManifest& manifest,
                               const shader::WarmupReport& report) noexcept {
    const auto cfg = MakeRuntimeConfig(dev.GetBackendType());
    const auto actual = shader::DeviceDiskCacheIdentity(dev, cfg.targetBackend, cfg.diskCacheIdentity.buildId,
                                                        cfg.diskCacheIdentity.engineCacheVersion);
    const bool available = dev.GetShaderCacheIdentity().IsAvailable();
    const bool compatible = manifest.Header().MatchesRuntime(actual);
    return manifest.Header().MatchesRuntime(cfg.diskCacheIdentity) && (!compatible || available) &&
           report.diskCacheCompatible == compatible && report.diskCacheResetRequired == !compatible &&
           report.totalEntries == kVariantCount && report.succeeded == kVariantCount &&
           report.cacheHits == 0u && report.failed == 0u && report.fallbackUsed == 0u;
}

// Helper: run one clean warm first frame (prewarmed via WarmupFromManifest before frame 1).
template <class DeviceT, class ReadbackFn>
inline Result<void> RunSingleWarmTrial(DeviceT& dev, AllocatorContext alloc, const SharedGpuState& gpu,
                                       const PipelineSpec (&specs)[kPipelineCount], NowUsFn nowUs, uint32_t trial,
                                       uint8_t* captureDst, ReadbackFn readback) noexcept {
    shader::ShaderLibrary library;
    shader::WarmupManifest validManifest;
    PipelineCache cache;
    Result<void> step = library.Initialize(alloc, dev, MakeRuntimeConfig(dev.GetBackendType()));
    if (step.IsOk()) {
        Result<shader::MountReport> mr = library.MountBundle(PackedFullBundle());
        if (mr.IsErr()) {
            step = mr.GetError();
        }
    }
    const double manifestStart = nowUs();
    if (step.IsOk()) {
        step = validManifest.LoadFromJson(alloc, PackedValidManifestJson());
    }

    PhaseTiming warmTiming{};
    if (step.IsOk()) {
        const double tPre0 = nowUs();
        shader::WarmupReport wr{};
        Result<shader::WarmupReport> wres = library.WarmupFromManifest(validManifest, shader::WarmupTier::Optional, &wr);
        const double modulesReady = nowUs();
        if (wres.IsErr()) {
            step = wres.GetError();
        } else if (!CheckInitialWarmup(dev, validManifest, wr)) {
            step = Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("warm manifest report mismatch"), 2u};
        }
        for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
            Result<shader::AcquiredShader> vs =
                library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
            Result<shader::AcquiredShader> fs =
                library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
            if (vs.IsErr()) {
                step = vs.GetError();
                break;
            }
            if (fs.IsErr()) {
                step = fs.GetError();
                break;
            }
            step = cache.CreatePipelineForSpec(dev, gpu.pipelineLayout, vs.Value().handle, fs.Value().handle, specs[i],
                                               i);
        }
        const double tPre1 = nowUs();
        warmTiming.prewarmUs = tPre1 - manifestStart;
        printf("preparation manifestUs=%.3f modulesUs=%.3f pipelinesUs=%.3f\n",
               tPre0 - manifestStart, modulesReady - tPre0, tPre1 - modulesReady);
    }

    if (step.IsOk()) {
        const uint32_t psoBefore = cache.creations;
        const uint64_t modBefore = library.Stats().modulesCreated;
        const uint64_t hitsBefore = library.Stats().cacheHits;
        const double frameStart = nowUs();
        for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
            const double tAcq0 = nowUs();
            Result<shader::AcquiredShader> vs =
                library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
            Result<shader::AcquiredShader> fs =
                library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
            const double tAcq1 = nowUs();
            warmTiming.shaderAcquireUs += (tAcq1 - tAcq0);
            if (vs.IsErr()) {
                step = vs.GetError();
                break;
            }
            if (fs.IsErr()) {
                step = fs.GetError();
                break;
            }
            if (!vs.Value().fromCache || !fs.Value().fromCache) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("warm first frame missed shader module cache"), 4u};
                break;
            }
        }
        if (step.IsOk()) {
            const double tDraw0 = nowUs();
            step = DrawAllPipelines(dev, alloc, gpu, cache, specs);
            const double tDraw1 = nowUs();
            warmTiming.drawSubmitUs = tDraw1 - tDraw0;
        }
        const double frameEnd = nowUs();
        warmTiming.firstFrameUs = frameEnd - frameStart;
        warmTiming.newModules = static_cast<uint32_t>(library.Stats().modulesCreated - modBefore);
        warmTiming.newPipelines = cache.creations - psoBefore;
        warmTiming.cacheHits = static_cast<uint32_t>(library.Stats().cacheHits - hitsBefore);

        printf("first_frame mode=warm trial=%u prewarmUs=%.3f shaderAcquireUs=%.3f pipelineCreateUs=%.3f "
               "drawSubmitUs=%.3f firstFrameUs=%.3f newModules=%u newPipelines=%u cacheHits=%u liveModules=%llu\n",
               trial, warmTiming.prewarmUs, warmTiming.shaderAcquireUs, warmTiming.pipelineCreateUs,
               warmTiming.drawSubmitUs, warmTiming.firstFrameUs, warmTiming.newModules, warmTiming.newPipelines,
               warmTiming.cacheHits, static_cast<unsigned long long>(library.Stats().liveModules));
    }

    if (step.IsOk() && captureDst != nullptr) {
        step = readback(dev, gpu.colorTex, Span<uint8_t>(captureDst, kImageBytes));
    }

    cache.DestroyAll(dev);
    library.Shutdown();
    (void)dev.WaitIdle();
    dev.CollectGarbage();
    return step;
}

// Phase 0: Cold-start first frame WITHOUT prewarm (trial 0 on brand-new GPU device).
template <class DeviceT, class ReadbackFn>
inline Result<void> RunColdFirstFramePhase(DeviceT& dev, AllocatorContext alloc, NowUsFn nowUs,
                                           ReadbackFn readback) noexcept {
    SharedGpuState gpu;
    PipelineSpec specs[kPipelineCount]{};
    BuildPipelineSpecs(specs);

    Result<void> step = gpu.Create(dev, alloc);
    if (step.IsOk()) {
        step = RunSingleColdTrial(dev, alloc, gpu, specs, nowUs, 0u, true, gImages[0], readback);
    }
    gpu.Destroy();
    return step;
}

// Phases 1, 2, 3:
//   Phase 1: Warm first frame driven by ShaderLibrary::WarmupFromManifest + prewarmed PSOs
//   Phase 2: Counter-example A (wrong driverVersion & wrong buildId diskCacheHeader -> cache invalidation & rebuild)
//   Phase 3: Counter-example B (missing required bootstrap variant -> strict reject, 0 leaks -> patch bundle -> single retry)
template <class DeviceT, class ReadbackFn>
inline Result<void> RunWarmAndNegativePhases(DeviceT& dev, AllocatorContext alloc, NowUsFn nowUs,
                                             ReadbackFn readback) noexcept {
    SharedGpuState gpu;
    PipelineSpec specs[kPipelineCount]{};
    BuildPipelineSpecs(specs);

    Result<void> step = gpu.Create(dev, alloc);
    if (step.IsErr()) {
        gpu.Destroy();
        return step;
    }

    // ---- Phase 1 (Warm) + Phase 2 (Counter-example A: stale diskCacheHeader invalidation & rebuild) ----
    {
        shader::ShaderLibrary library;
        shader::WarmupManifest validManifest;
        PipelineCache cache;

        step = library.Initialize(alloc, dev, MakeRuntimeConfig(dev.GetBackendType()));
        if (step.IsOk()) {
            Result<shader::MountReport> mr = library.MountBundle(PackedFullBundle());
            if (mr.IsErr()) {
                step = mr.GetError();
            }
        }
        const double manifestStart = nowUs();
        if (step.IsOk()) {
            step = validManifest.LoadFromJson(alloc, PackedValidManifestJson());
        }

        // Prewarm step BEFORE first frame: WarmupFromManifest + manifest-driven real pipeline creation.
        PhaseTiming warmTiming{};
        uint64_t warmModuleHandles[kPipelineCount * 2u]{};
        uint64_t warmPipelineHandles[kPipelineCount]{};
        if (step.IsOk()) {
            const double tPre0 = nowUs();
            shader::WarmupReport wr{};
            Result<shader::WarmupReport> wres = library.WarmupFromManifest(validManifest, shader::WarmupTier::Optional, &wr);
            const double modulesReady = nowUs();
            if (wres.IsErr()) {
                step = wres.GetError();
            } else if (!CheckInitialWarmup(dev, validManifest, wr)) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("warm manifest report mismatch"), 2u};
            }

            for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
                Result<shader::AcquiredShader> vs = library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
                Result<shader::AcquiredShader> fs = library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
                if (vs.IsErr()) {
                    step = vs.GetError();
                    break;
                }
                if (fs.IsErr()) {
                    step = fs.GetError();
                    break;
                }
                if (!vs.Value().fromCache || !fs.Value().fromCache) {
                    step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                                 StringView("expected prewarmed shader module cache hit"), 3u};
                    break;
                }
                warmModuleHandles[i * 2u + 0u] = vs.Value().handle.value;
                warmModuleHandles[i * 2u + 1u] = fs.Value().handle.value;
                step = cache.CreatePipelineForSpec(dev, gpu.pipelineLayout, vs.Value().handle, fs.Value().handle, specs[i], i);
                if (step.IsOk()) {
                    warmPipelineHandles[i] = cache.handles[i].value;
                }
            }
            const double tPre1 = nowUs();
            warmTiming.prewarmUs = tPre1 - manifestStart;
            printf("warmup phase=warm identityAvailable=%d compatible=%d resetRequired=%d total=%u succeeded=%u "
                   "failed=%u cacheHits=%u fallback=%u invalidations=%llu\n",
                   dev.GetShaderCacheIdentity().IsAvailable() ? 1 : 0, wr.diskCacheCompatible ? 1 : 0,
                   wr.diskCacheResetRequired ? 1 : 0, wr.totalEntries, wr.succeeded, wr.failed, wr.cacheHits,
                   wr.fallbackUsed, static_cast<unsigned long long>(library.Stats().diskCacheInvalidations));
            printf("preparation manifestUs=%.3f modulesUs=%.3f pipelinesUs=%.3f\n",
                   tPre0 - manifestStart, modulesReady - tPre0, tPre1 - modulesReady);
        }

        // Warm first frame: zero shader compilations, zero pipeline creations; direct cache reuse + draw!
        if (step.IsOk()) {
            const uint32_t psoBefore = cache.creations;
            const uint64_t modBefore = library.Stats().modulesCreated;
            const uint64_t hitsBefore = library.Stats().cacheHits;
            const double frameStart = nowUs();

            for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
                const double tAcq0 = nowUs();
                Result<shader::AcquiredShader> vs = library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
                Result<shader::AcquiredShader> fs = library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
                const double tAcq1 = nowUs();
                warmTiming.shaderAcquireUs += (tAcq1 - tAcq0);
                if (vs.IsErr()) {
                    step = vs.GetError();
                    break;
                }
                if (fs.IsErr()) {
                    step = fs.GetError();
                    break;
                }
                if (!vs.Value().fromCache || !fs.Value().fromCache) {
                    step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                                 StringView("warm first frame missed shader module cache"), 4u};
                    break;
                }
            }
            if (step.IsOk()) {
                const double tDraw0 = nowUs();
                step = DrawAllPipelines(dev, alloc, gpu, cache, specs);
                const double tDraw1 = nowUs();
                warmTiming.drawSubmitUs = tDraw1 - tDraw0;
            }
            const double frameEnd = nowUs();
            warmTiming.firstFrameUs = frameEnd - frameStart;
            warmTiming.newModules = static_cast<uint32_t>(library.Stats().modulesCreated - modBefore);
            warmTiming.newPipelines = cache.creations - psoBefore;
            warmTiming.cacheHits = static_cast<uint32_t>(library.Stats().cacheHits - hitsBefore);

            printf("first_frame mode=warm trial=0 prewarmUs=%.3f shaderAcquireUs=%.3f pipelineCreateUs=%.3f "
                   "drawSubmitUs=%.3f firstFrameUs=%.3f newModules=%u newPipelines=%u cacheHits=%u liveModules=%llu\n",
                   warmTiming.prewarmUs, warmTiming.shaderAcquireUs, warmTiming.pipelineCreateUs, warmTiming.drawSubmitUs,
                   warmTiming.firstFrameUs, warmTiming.newModules, warmTiming.newPipelines, warmTiming.cacheHits,
                   static_cast<unsigned long long>(library.Stats().liveModules));
        }

        if (step.IsOk()) {
            step = readback(dev, gpu.colorTex, Span<uint8_t>(gImages[1], kImageBytes));
            if (step.IsOk()) {
                step = CheckRejectedContent(alloc, library, cache, specs);
            }
            if (step.IsOk()) {
                step = CheckTailDraw(dev, alloc, gpu, cache, specs, library, 1, readback);
            }
        }

        const uint64_t initialResets = library.Stats().diskCacheInvalidations;
        if (step.IsOk()) {
            shader::WarmupReport replay{};
            if (library.WarmupFromManifest(validManifest, shader::WarmupTier::Optional, &replay).IsErr() ||
                replay.diskCacheCompatible != (initialResets == 0u) || replay.diskCacheResetRequired ||
                replay.succeeded != kVariantCount || replay.cacheHits != kVariantCount ||
                replay.failed != 0u || replay.fallbackUsed != 0u ||
                library.Stats().diskCacheInvalidations != initialResets) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("warm replay mismatch"), 4u};
            } else {
                printf("manifest_replay hits=%u resetRequired=0\n", replay.cacheHits);
            }
        }

        // Counter-example A1 (driverVersion mismatch) & A2 (buildId mismatch):
        // Must mark diskCacheCompatible=0, diskCacheResetRequired=1, invalidate & destroy old modules,
        // rebuild real pipelines with fresh handles, and render pixel-identical output.
        struct StaleCase {
            const char* name;
            StringView manifestJson;
            uint32_t captureIndex;
            uint64_t expectedInvalidations;
        };
        const StaleCase staleCases[2] = {
            {"stale_driver", PackedStaleDriverManifestJson(), 2u, initialResets + 1u},
            {"stale_build",  PackedStaleBuildManifestJson(),  3u, initialResets + 2u},
        };

        uint64_t prevModuleHandles[kPipelineCount * 2u]{};
        uint64_t prevPipelineHandles[kPipelineCount]{};
        memcpy(prevModuleHandles, warmModuleHandles, sizeof(prevModuleHandles));
        memcpy(prevPipelineHandles, warmPipelineHandles, sizeof(prevPipelineHandles));

        for (uint32_t c = 0u; c < 2u && step.IsOk(); ++c) {
            const double rebuildStart = nowUs();
            shader::WarmupManifest staleManifest;
            step = staleManifest.LoadFromJson(alloc, staleCases[c].manifestJson);
            if (step.IsErr()) {
                break;
            }
            // Release dependent RenderPipelines before ShaderLibrary invalidates and destroys
            // stale ShaderModules (DeviceBase guards live pipeline->shader references).
            const shader::ShaderLibraryConfig rtCfg = MakeRuntimeConfig(dev.GetBackendType());
            if (!staleManifest.Header().MatchesRuntime(rtCfg.diskCacheIdentity)) {
                cache.DestroyAll(dev);
            }
            const uint64_t destroyedBefore = library.Stats().modulesDestroyed;
            shader::WarmupReport sr{};
            Result<shader::WarmupReport> sres = library.WarmupFromManifest(staleManifest, shader::WarmupTier::Optional, &sr);
            if (sres.IsErr()) {
                step = sres.GetError();
                break;
            }
            (void)dev.WaitIdle();
            dev.CollectGarbage();
            const uint64_t destroyedDelta = library.Stats().modulesDestroyed - destroyedBefore;
            shader::WarmupReport repeated{};
            if (library.WarmupFromManifest(staleManifest, shader::WarmupTier::Optional, &repeated).IsErr() ||
                repeated.diskCacheCompatible || repeated.diskCacheResetRequired || repeated.cacheHits != kVariantCount) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("stale header evicted rebuilt modules"), 5u};
                break;
            }
            if (sr.diskCacheCompatible || !sr.diskCacheResetRequired || sr.succeeded != kVariantCount ||
                sr.failed != 0u || sr.cacheHits != 0u || destroyedDelta != kVariantCount ||
                library.Stats().diskCacheInvalidations != staleCases[c].expectedInvalidations) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("stale diskCacheHeader did not trigger clean invalidation and rebuild"), 5u + c};
                break;
            }

            // Rebuild all graphics pipelines from freshly recreated shader modules.
            uint32_t distinctModules = 0u;
            uint32_t distinctPipelines = 0u;
            for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
                Result<shader::AcquiredShader> vs = library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
                Result<shader::AcquiredShader> fs = library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
                if (vs.IsErr()) {
                    step = vs.GetError();
                    break;
                }
                if (fs.IsErr()) {
                    step = fs.GetError();
                    break;
                }
                if (vs.Value().handle.value != prevModuleHandles[i * 2u + 0u]) {
                    ++distinctModules;
                }
                if (fs.Value().handle.value != prevModuleHandles[i * 2u + 1u]) {
                    ++distinctModules;
                }
                prevModuleHandles[i * 2u + 0u] = vs.Value().handle.value;
                prevModuleHandles[i * 2u + 1u] = fs.Value().handle.value;
                step = cache.CreatePipelineForSpec(dev, gpu.pipelineLayout, vs.Value().handle, fs.Value().handle, specs[i], i);
                if (step.IsOk()) {
                    if (cache.handles[i].value != prevPipelineHandles[i]) {
                        ++distinctPipelines;
                    }
                    prevPipelineHandles[i] = cache.handles[i].value;
                }
            }
            if (step.IsOk() && (distinctModules != kPipelineCount * 2u || distinctPipelines != kPipelineCount)) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("rebuilt shader/pipeline handles must differ from invalidated handles"), 7u + c};
                break;
            }
            if (step.IsOk()) {
                step = DrawAllPipelines(dev, alloc, gpu, cache, specs);
            }
            if (step.IsOk()) {
                printf("rebuild case=%s throughSubmitUs=%.3f\n", staleCases[c].name, nowUs() - rebuildStart);
                step = readback(dev, gpu.colorTex, Span<uint8_t>(gImages[staleCases[c].captureIndex], kImageBytes));
                if (step.IsOk()) {
                    step = CheckTailDraw(dev, alloc, gpu, cache, specs, library, staleCases[c].captureIndex, readback);
                }
            }
            if (step.IsOk()) {
                printf("neg_cache_invalidate case=%s compatible=%d resetRequired=%d destroyedOldModules=%llu "
                       "rebuiltModules=%u distinctModules=%u distinctPipelines=%u invalidations=%llu\n",
                       staleCases[c].name, sr.diskCacheCompatible ? 1 : 0, sr.diskCacheResetRequired ? 1 : 0,
                       static_cast<unsigned long long>(destroyedDelta), sr.succeeded, distinctModules,
                       distinctPipelines, static_cast<unsigned long long>(library.Stats().diskCacheInvalidations));
            }
        }

        cache.DestroyAll(dev);
        library.Shutdown();
        (void)dev.WaitIdle();
        dev.CollectGarbage();
    }

    // ---- Paired Cold vs Warm Repeat Trials (trials 1 and 2 on warmed device queue for stable median) ----
    for (uint32_t t = 1u; t <= 2u && step.IsOk(); ++t) {
        step = RunSingleColdTrial(dev, alloc, gpu, specs, nowUs, t, false, nullptr, readback);
        if (step.IsOk()) {
            step = RunSingleWarmTrial(dev, alloc, gpu, specs, nowUs, t, nullptr, readback);
        }
    }

    // ---- Phase 3 (Counter-example B: missing required bootstrap variant -> strict reject, 0 leaks -> patch -> retry) ----
    if (step.IsOk()) {
        shader::ShaderLibrary library;
        shader::WarmupManifest validManifest;
        PipelineCache cache;

        step = library.Initialize(alloc, dev, MakeRuntimeConfig(dev.GetBackendType()));
        if (step.IsOk()) {
            step = validManifest.LoadFromJson(alloc, PackedValidManifestJson());
        }
        if (step.IsOk()) {
            const StringView required[] = {StringView(kKeySpriteVs), StringView(kKeySpriteFsBase),
                                            StringView(kKeySdfTextVs), StringView(kKeySdfTextFsBase)};
            shader::WarmupManifest candidate;
            step = candidate.LoadFromJson(alloc, ManifestText(kTruncatedManifest));
            if (step.IsOk() && candidate.Require({required, 4}, shader::WarmupTier::Bootstrap).Code() != ErrorCode::NotFound) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("truncated manifest accepted"), 10u};
            }
            if (step.IsOk()) {
                step = validManifest.Require({required, 4}, shader::WarmupTier::Bootstrap);
            }
        }
        if (step.IsOk()) {
            const Result<shader::MountReport> wrong = library.MountProjectBundle(
                    {kWrongFragment, sizeof(kWrongFragment) - 1u}, validManifest);
            if (wrong.Code() != ErrorCode::IncompatibleContent || library.MountedBundleCount() != 0) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"), StringView("wrong fragment mounted"), 10u};
            }
        }
        if (step.IsOk()) {
            Result<shader::MountReport> mrPartial = library.MountProjectBundle(PackedMissingRequiredBundle(), validManifest);
            if (mrPartial.IsErr()) {
                step = mrPartial.GetError();
            } else if (mrPartial.Value().acceptedForTarget != (kVariantCount - 1u)) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("unexpected variant count in missing-required bundle"), 10u};
            }
        }

        // Strict rejection: Bootstrap warmup MUST fail with NotFound and zero silent fallbacks.
        if (step.IsOk()) {
            shader::WarmupReport failReport{};
            Result<shader::WarmupReport> failRes =
                library.WarmupFromManifest(validManifest, shader::WarmupTier::Bootstrap, &failReport);
            const bool rejectedWarmup = failRes.IsErr() && failRes.Code() == ErrorCode::NotFound &&
                                        failReport.failed == 1u && failReport.fallbackUsed == 0u &&
                                        failReport.firstError == ErrorCode::NotFound && !cache.ready &&
                                        library.CachedModuleCount() == 0u && library.Stats().modulesCreated == 0u;

            if (rejectedWarmup) {
                printf("project_gate rejectedFragment=1 missingLast=1\n");
            }
            // Direct acquire of missing required variant must also strictly fail without fallback.
            Result<shader::AcquiredShader> missingDirect =
                library.AcquireVariant(StringView(kKeySdfTextFsBase), rhi::ShaderStage::Fragment);
            const bool rejectedDirect = missingDirect.IsErr() && missingDirect.Code() == ErrorCode::NotFound;

            // Startup gate refuses to create pipelines or draw; release partial modules with 0 leaks.
            library.ClearModuleCache();
            (void)dev.WaitIdle();
            dev.CollectGarbage();
            const size_t liveShadersAfterReject = dev.LiveShaderCount();
            const size_t livePipelinesAfterReject = dev.LiveRenderPipelineCount();

            printf("neg_missing_required rejectedWarmup=%d errorCode=%u failedEntries=%u fallbackUsed=%u "
                   "rejectedDirect=%d liveShadersAfterCleanup=%llu livePipelinesAfterCleanup=%llu "
                   "modulesCreated=%llu modulesDestroyed=%llu\n",
                   rejectedWarmup ? 1 : 0, static_cast<unsigned>(failRes.IsErr() ? failRes.Code() : ErrorCode::Ok),
                   failReport.failed, failReport.fallbackUsed, rejectedDirect ? 1 : 0,
                   static_cast<unsigned long long>(liveShadersAfterReject),
                   static_cast<unsigned long long>(livePipelinesAfterReject),
                   static_cast<unsigned long long>(library.Stats().modulesCreated),
                   static_cast<unsigned long long>(library.Stats().modulesDestroyed));

            if (!rejectedWarmup || !rejectedDirect || liveShadersAfterReject != 0u ||
                livePipelinesAfterReject != 0u ||
                library.Stats().modulesCreated != library.Stats().modulesDestroyed) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("missing required variant did not strictly reject with zero leaks"), 11u};
            }
        }

        // Patch bundle mounted into the SAME ShaderLibrary session, then retry warmup ONCE!
        if (step.IsOk()) {
            Result<shader::MountReport> mrPatch = library.MountProjectBundle(PackedPatchRequiredBundle(), validManifest);
            if (mrPatch.IsErr()) {
                step = mrPatch.GetError();
            } else if (mrPatch.Value().acceptedForTarget != 1u || library.MountedBundleCount() != 2u) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("patch bundle mount did not supply the missing variant"), 12u};
            }
        }
        if (step.IsOk()) {
            shader::WarmupReport retryReport{};
            Result<shader::WarmupReport> retryRes =
                library.WarmupFromManifest(validManifest, shader::WarmupTier::Optional, &retryReport);
            if (retryRes.IsErr()) {
                step = retryRes.GetError();
            } else if (!CheckInitialWarmup(dev, validManifest, retryReport)) {
                step = Error{ErrorCode::InvalidState, StringView("Wire05"),
                             StringView("same-session retry warmup did not cleanly succeed"), 13u};
            } else {
                for (uint32_t i = 0u; i < kPipelineCount && step.IsOk(); ++i) {
                    Result<shader::AcquiredShader> vs =
                        library.AcquireVariant(StringView(specs[i].vsKey), rhi::ShaderStage::Vertex);
                    Result<shader::AcquiredShader> fs =
                        library.AcquireVariant(StringView(specs[i].fsKey), rhi::ShaderStage::Fragment);
                    if (vs.IsErr()) {
                        step = vs.GetError();
                        break;
                    }
                    if (fs.IsErr()) {
                        step = fs.GetError();
                        break;
                    }
                    step = cache.CreatePipelineForSpec(dev, gpu.pipelineLayout, vs.Value().handle, fs.Value().handle,
                                                       specs[i], i);
                }
                if (step.IsOk()) {
                    step = DrawAllPipelines(dev, alloc, gpu, cache, specs);
                }
                if (step.IsOk()) {
                    step = readback(dev, gpu.colorTex, Span<uint8_t>(gImages[4], kImageBytes));
                    if (step.IsOk()) {
                        step = CheckTailDraw(dev, alloc, gpu, cache, specs, library, 4, readback);
                    }
                }
                if (step.IsOk()) {
                    printf("retry_after_patch mountedBundles=%llu succeeded=%u failed=%u fallbackUsed=%u "
                           "liveModules=%llu\n",
                           static_cast<unsigned long long>(library.MountedBundleCount()), retryReport.succeeded,
                           retryReport.failed, retryReport.fallbackUsed,
                           static_cast<unsigned long long>(library.Stats().liveModules));
                }
            }
        }

        cache.DestroyAll(dev);
        library.Shutdown();
        (void)dev.WaitIdle();
        dev.CollectGarbage();
    }

    gpu.Destroy();
    return step;
}

} // namespace nova::wire05_shader_prewarm
