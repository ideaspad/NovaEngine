#pragma once

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "canvas_composer.hpp"
#include "canvas_output_2d.hpp"
#include "commands/command_encoder.hpp"
#include "device/device_base.hpp"
#include "draw_types.hpp"
#include "glyph_atlas.hpp"
#include "gpu_shaders.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "vfx.hpp"

namespace nova::render2d_gpu {

inline constexpr uint32_t kWidth = 256u;
inline constexpr uint32_t kHeight = 256u;
inline constexpr uint32_t kImageBytes = kWidth * kHeight * 4u;
inline constexpr uint32_t kCaptureCount = 3u; // 0=mixed, 1=same_tex_1k, 2=restored

inline uint8_t gImages[kCaptureCount][kImageBytes]{};
inline uint8_t gParityRefImage[kImageBytes]{};
inline uint64_t gParityRefHash = 0u;
inline bool gHasParityRef = false;
inline HeapAllocator gHeap;

inline uint64_t ComputeImageFnv1a64(const uint8_t* data, size_t bytes) noexcept {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0u; i < bytes; ++i) {
        h ^= static_cast<uint64_t>(data[i]);
        h *= UINT64_C(1099511628211);
    }
    return h;
}

inline bool CheckDeviceCleanTagged(rhi::DeviceBase& device, const char* tag) noexcept {
    const size_t live = device.LiveBufferCount() + device.LiveTextureCount() + device.LiveTextureViewCount() +
                        device.LiveSamplerCount() + device.LiveShaderCount() + device.LiveBindGroupCount() +
                        device.LiveBindGroupLayoutCount() + device.LivePipelineLayoutCount() +
                        device.LiveRenderPipelineCount() + device.LiveFenceCount() + device.LiveSwapchainCount();
    const size_t pending = device.PendingDeferredCount();
    printf("r10_device_clean tag=%s live=%llu pending=%llu\n", tag, static_cast<unsigned long long>(live),
           static_cast<unsigned long long>(pending));
    return live == 0u && pending == 0u;
}

struct GpuInstance2D {
    float x = 0.0f;
    float y = 0.0f;
    float sx = 0.0f;
    float sy = 0.0f;
    float rotation = 0.0f;
    float zDepth = 0.0f;
    float texSlot = 0.0f;
    float shapeType = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};
static_assert(sizeof(GpuInstance2D) == 64);

struct GpuVertex2D {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};
static_assert(sizeof(GpuVertex2D) == 32);

inline bool CheckResult(Result<void> result, const char* context) noexcept {
    if (result.IsOk()) {
        return true;
    }
    const Error& err = result.GetError();
    printf("error context=%s code=%u position=%u msg=%.*s\n", context, static_cast<unsigned>(err.code), err.position,
           static_cast<int>(err.message.Size()), err.message.Data());
    return false;
}

inline bool CheckDeviceClean(rhi::DeviceBase& device) noexcept {
    const size_t live = device.LiveBufferCount() + device.LiveTextureCount() + device.LiveTextureViewCount() +
                        device.LiveSamplerCount() + device.LiveShaderCount() + device.LiveBindGroupCount() +
                        device.LiveBindGroupLayoutCount() + device.LivePipelineLayoutCount() +
                        device.LiveRenderPipelineCount() + device.LiveFenceCount() + device.LiveSwapchainCount();
    const size_t pending = device.PendingDeferredCount();
    printf("live=%llu pending=%llu\n", static_cast<unsigned long long>(live), static_cast<unsigned long long>(pending));
    return live == 0u && pending == 0u;
}

inline bool CheckHeapClean() noexcept {
    printf("leaks=%llu bytes=%llu invalid=%llu\n", static_cast<unsigned long long>(gHeap.ActiveCount()),
           static_cast<unsigned long long>(gHeap.ActiveBytes()),
           static_cast<unsigned long long>(gHeap.InvalidDeallocationCount()));
    return gHeap.ActiveCount() == 0u && gHeap.ActiveBytes() == 0u && gHeap.InvalidDeallocationCount() == 0u &&
           gHeap.CrossContextDeallocationCount() == 0u;
}

template <class T>
inline Result<void> TakeHandle(Result<T> res, T& out) noexcept {
    if (res.IsErr()) {
        return res.GetError();
    }
    out = res.Value();
    return Result<void>::Success();
}

inline Result<void> UploadTextureData(rhi::IDevice& device, AllocatorContext alloc, rhi::TextureHandle texture,
                                      uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                                      Span<const uint8_t> pixels) noexcept {
    rhi::BufferDesc bd;
    bd.label = StringView("Render2DGpu.TexUpload");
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
            copy.bytesPerRow = width * bytesPerPixel;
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
    if (step.IsErr()) {
        return step;
    }
    if (destroyed.IsErr()) {
        return destroyed;
    }
    return waited;
}

inline void BuildAtlasAPixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    // 96x96 RGBA8Unorm atlas with four 48x48 tiles (1:1 texel-to-pixel alignment for 48x48 sprites).
    const uint32_t halfW = w / 2u;
    const uint32_t halfH = h / 2u;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = 255u;
            uint8_t g = 255u;
            uint8_t b = 255u;
            uint8_t a = 255u;
            if (x < halfW && y < halfH) {
                // Tile 0 (TL): crimson / gold 12x12 checkerboard
                const bool chk = (((x / 12u) + (y / 12u)) & 1u) == 0u;
                r = chk ? 220u : 248u;
                g = chk ? 48u : 200u;
                b = chk ? 56u : 48u;
            } else if (x >= halfW && y < halfH) {
                // Tile 1 (TR): teal background + bright lime diamond
                const int32_t dx = static_cast<int32_t>(x - halfW) - 24;
                const int32_t dy = static_cast<int32_t>(y) - 24;
                const int32_t adx = dx < 0 ? -dx : dx;
                const int32_t ady = dy < 0 ? -dy : dy;
                if (adx + ady <= 16) {
                    r = 120u;
                    g = 248u;
                    b = 96u;
                } else {
                    r = 24u;
                    g = 156u;
                    b = 168u;
                }
            } else if (x < halfW && y >= halfH) {
                // Tile 2 (BL): cobalt + cyan horizontal stripes
                const bool band = (((y - halfH) / 6u) & 1u) == 0u;
                r = band ? 48u : 112u;
                g = band ? 104u : 232u;
                b = band ? 240u : 255u;
            } else {
                // Tile 3 (BR): solid white
                r = 255u;
                g = 255u;
                b = 255u;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = a;
        }
    }
}

inline void BuildAtlasBPixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    // 48x48 RGBA8Unorm emblem atlas (1:1 texel-to-pixel alignment for 48x48 Sprite 2).
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = 96u;
            uint8_t g = 36u;
            uint8_t b = 152u;
            const bool outerBorder = (x < 5u || y < 5u || x >= w - 5u || y >= h - 5u);
            const bool cross = ((x >= 19u && x < 29u) || (y >= 19u && y < 29u)) &&
                               (x >= 9u && x < 39u && y >= 9u && y < 39u);
            if (outerBorder) {
                r = 255u;
                g = 176u;
                b = 32u;
            } else if (cross) {
                r = 240u;
                g = 64u;
                b = 208u;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = 255u;
        }
    }
}

inline void BuildParticleAtlasPixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    // 32x32 2x2 SubUV frames (each 16x16)
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t col = x / 16u;
            const uint32_t row = y / 16u;
            const int32_t lx = static_cast<int32_t>(x % 16u) - 8;
            const int32_t ly = static_cast<int32_t>(y % 16u) - 8;
            const int32_t adx = lx < 0 ? -lx : lx;
            const int32_t ady = ly < 0 ? -ly : ly;
            const int32_t dist2 = lx * lx + ly * ly;
            uint8_t alpha = 0u;
            if (row == 0u && col == 0u) {
                alpha = (adx + ady <= 7) ? 255u : 0u; // Diamond
            } else if (row == 0u && col == 1u) {
                alpha = (dist2 <= 42) ? 255u : 0u; // Disc
            } else if (row == 1u && col == 0u) {
                alpha = (dist2 <= 49 && dist2 >= 12) ? 255u : (dist2 < 12 ? 192u : 0u); // Ring
            } else {
                alpha = (adx <= 3 || ady <= 3) && (adx <= 7 && ady <= 7) ? 255u : 0u; // Plus star
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = 255u;
            outRgba[idx + 1u] = 255u;
            outRgba[idx + 2u] = 255u;
            outRgba[idx + 3u] = alpha;
        }
    }
}

inline void BuildTrailTexturePixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = 255u;
            uint8_t g = 255u;
            uint8_t b = 255u;
            if (y < 4u) {
                r = 160u;
                g = 248u;
                b = 255u;
            } else if (y >= 12u) {
                r = 96u;
                g = 176u;
                b = 255u;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = 255u;
        }
    }
}

inline vfx::EmitterDesc MakeWorldVfxEmitter() noexcept {
    vfx::EmitterDesc d{};
    d.emitterId = 501u;
    d.simulation.maxParticles = 24u;
    d.simulation.localSpace = false;
    d.simulation.simMode = vfx::SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(0x55AA1234FEDCBA98);
    d.simulation.streamId = 7u;
    d.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age | vfx::Attr_Lifetime |
                      vfx::Attr_Size | vfx::Attr_Rotation | vfx::Attr_SubUV;
    d.spawnRate = 120.0f;
    d.bursts[0] = vfx::BurstEntry{0.0f, 6u, 2u, 0.05f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.25f;
    d.lifetimeMax = 0.45f;
    d.initShape.kind = vfx::InitShapeKind::Circle;
    d.initShape.radius = 6.0f;
    d.velocityMin = vfx::Vec3(-18.0f, -24.0f, 0.0f);
    d.velocityMax = vfx::Vec3(18.0f, 16.0f, 0.0f);
    d.radialSpeedMin = 4.0f;
    d.radialSpeedMax = 14.0f;
    d.initialSizeMin = Vec2(10.0f, 10.0f);
    d.initialSizeMax = Vec2(14.0f, 14.0f);
    d.initialColorRGBA = render::PackRGBA8(255u, 210u, 70u, 255u);
    d.initialRotationMin = 0.0f;
    d.initialRotationMax = 0.0f;
    d.angularVelocity = 0.0f;
    d.defaultZDepth = 0.40f;
    d.gravity = vfx::Vec3(0.0f, 20.0f, 0.0f);
    d.drag = 0.2f;
    d.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(12.0f, 12.0f)};
    d.sizeOverLife.keys[1] = vfx::SizeKey{0.5f, Vec2(16.0f, 16.0f)};
    d.sizeOverLife.keys[2] = vfx::SizeKey{1.0f, Vec2(8.0f, 8.0f)};
    d.sizeOverLife.keyCount = 3u;
    d.colorOverLife.keys[0] = vfx::ColorKey{0.0f, render::PackRGBA8(255u, 232u, 96u, 255u)};
    d.colorOverLife.keys[1] = vfx::ColorKey{1.0f, render::PackRGBA8(255u, 88u, 32u, 200u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.fps = 0.0f;
    d.subUv.loop = true;

    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 16u;
    d.ribbon.pointLifetime = 0.4f;
    d.ribbon.minVertexDistance = 2.0f;
    d.ribbon.widthStart = 18.0f;
    d.ribbon.widthEnd = 8.0f;
    d.ribbon.colorStartRGBA = render::PackRGBA8(64u, 224u, 255u, 255u);
    d.ribbon.colorEndRGBA = render::PackRGBA8(32u, 112u, 255u, 220u);
    d.ribbon.zDepth = 0.45f;

    d.outputs[0] = vfx::OutputConfig{};
    d.outputs[0].type = vfx::OutputType::CanvasTrail;
    d.outputs[0].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[0].sortingLayer = 1;
    d.outputs[0].zIndex = 0;
    d.outputs[0].zDepth = 0.45f;
    d.outputs[0].sortBackToFront = false;

    d.outputs[1] = vfx::OutputConfig{};
    d.outputs[1].type = vfx::OutputType::CanvasQuad;
    d.outputs[1].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[1].sortingLayer = 1;
    d.outputs[1].zIndex = 1;
    d.outputs[1].zDepth = 0.40f;
    d.outputs[1].sortBackToFront = false;

    d.outputCount = 2u;
    return d;
}

inline vfx::EmitterDesc MakeScreenClippedVfxEmitter() noexcept {
    vfx::EmitterDesc d{};
    d.emitterId = 502u;
    d.simulation.maxParticles = 10u;
    d.simulation.localSpace = false;
    d.simulation.simMode = vfx::SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(0x1122334455667788);
    d.simulation.streamId = 3u;
    d.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age | vfx::Attr_Lifetime |
                      vfx::Attr_Size | vfx::Attr_SubUV;
    d.spawnRate = 60.0f;
    d.bursts[0] = vfx::BurstEntry{0.0f, 5u, 1u, 0.05f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.35f;
    d.lifetimeMax = 0.55f;
    d.initShape.kind = vfx::InitShapeKind::Box;
    d.initShape.halfExtents = Vec2(16.0f, 10.0f);
    d.velocityMin = vfx::Vec3(-6.0f, -6.0f, 0.0f);
    d.velocityMax = vfx::Vec3(6.0f, 6.0f, 0.0f);
    d.initialSizeMin = Vec2(10.0f, 10.0f);
    d.initialSizeMax = Vec2(12.0f, 12.0f);
    d.initialColorRGBA = render::PackRGBA8(110u, 255u, 160u, 255u);
    d.defaultZDepth = 0.15f;
    d.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(12.0f, 12.0f)};
    d.sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2(10.0f, 10.0f)};
    d.sizeOverLife.keyCount = 2u;
    d.colorOverLife.keys[0] = vfx::ColorKey{0.0f, render::PackRGBA8(110u, 255u, 160u, 255u)};
    d.colorOverLife.keys[1] = vfx::ColorKey{1.0f, render::PackRGBA8(220u, 255u, 96u, 255u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.fps = 0.0f;
    d.subUv.loop = true;

    d.outputs[0] = vfx::OutputConfig{};
    d.outputs[0].type = vfx::OutputType::CanvasQuad;
    d.outputs[0].canvasTarget = vfx::CanvasTarget::ScreenCanvas;
    d.outputs[0].sortingLayer = 0;
    d.outputs[0].zIndex = 2;
    d.outputs[0].zDepth = 0.15f;
    d.outputs[0].sortBackToFront = false;
    d.outputCount = 1u;
    return d;
}

inline Result<void> EmitGlyphRun(render::Graphics2D& graphics, ui::DynamicGlyphAtlas& atlas,
                                 ui::DesktopGlyphRasterizer& rasterizer, rhi::TextureHandle glyphTex,
                                 rhi::RenderPipelineHandle quadPipe, rhi::SamplerHandle sampler,
                                 Span<const uint32_t> codepoints, float startX, float baselineY, uint16_t pixelSize,
                                 uint32_t colorRGBA, int16_t sortingLayer, int16_t zIndex,
                                 AllocatorContext alloc) noexcept {
    Array<render::Instance2D> glyphInstances(alloc);
    if (!glyphInstances.Reserve(codepoints.Size())) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render2DGpu"),
                                           StringView("glyph instance reserve failed"), 1u});
    }
    const ui::GlyphAtlasStats& stats = atlas.Stats();
    const float invW = 1.0f / static_cast<float>(stats.pageWidth);
    const float invH = 1.0f / static_cast<float>(stats.pageHeight);
    const uint32_t familyHash = static_cast<uint32_t>(Hash64("NovaSans", 8u, 0x11u));
    float penX = startX;
    for (size_t i = 0; i < codepoints.Size(); ++i) {
        ui::GlyphKey key{};
        key.fontFamilyHash = familyHash;
        key.codepoint = codepoints[i];
        key.pixelSize = pixelSize;
        key.weight = 400u;
        key.scaleMilli = 1000u;
        key.style = 0u;
        key.fontVersion = 1u;
        const ui::AtlasGlyphEntry entry = atlas.ResolveGlyph(key, StringView("NovaSans"), rasterizer);
        if (!entry.isWhitespace && entry.bitmapWidth > 0 && entry.bitmapHeight > 0) {
            const float x0 = penX + static_cast<float>(entry.bearingX);
            const float y0 = baselineY - static_cast<float>(entry.bearingY);
            const float bw = static_cast<float>(entry.bitmapWidth);
            const float bh = static_cast<float>(entry.bitmapHeight);
            render::Instance2D q{};
            q.x = x0 + bw * 0.5f;
            q.y = y0 + bh * 0.5f;
            q.sx = bw;
            q.sy = bh;
            q.rotation = 0.0f;
            q.zDepth = 0.1f;
            q.colorRGBA = colorRGBA;
            q.packedFlags = render::PackInstanceFlags(0u, render::ShapeType2D::Glyph,
                                                      static_cast<uint8_t>(render::BlendMode2D::Alpha), 0u);
            q.u0 = static_cast<float>(entry.atlasX) * invW;
            q.v0 = static_cast<float>(entry.atlasY) * invH;
            q.u1 = static_cast<float>(entry.atlasX + static_cast<uint32_t>(entry.bitmapWidth)) * invW;
            q.v1 = static_cast<float>(entry.atlasY + static_cast<uint32_t>(entry.bitmapHeight)) * invH;
            (void)glyphInstances.TryPushBack(q);
        }
        penX += static_cast<float>(entry.advancePx);
    }

    if (glyphInstances.IsEmpty()) {
        return Result<void>::Success();
    }
    render::DrawSubmitOptions opts{};
    opts.pipeline = quadPipe;
    opts.sampler = sampler;
    opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    opts.sortingLayer = sortingLayer;
    opts.zIndex = zIndex;
    return graphics.DrawInstances(glyphTex, glyphInstances.AsSpan(), opts);
}

enum class CaptureMode : uint8_t {
    MixedScene = 0,
    SameTexture1K = 1,
    MultiFrameQuadParity = 2,
};

struct GpuFrameResources {
    rhi::IDevice& device;
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::TextureHandle atlasATex{};
    rhi::TextureViewHandle atlasAView{};
    rhi::TextureHandle atlasBTex{};
    rhi::TextureViewHandle atlasBView{};
    rhi::TextureHandle particleTex{};
    rhi::TextureViewHandle particleView{};
    rhi::TextureHandle trailTex{};
    rhi::TextureViewHandle trailView{};
    rhi::TextureViewHandle glyphView{};
    rhi::SamplerHandle nearestSampler{};
    rhi::BindGroupLayoutHandle quadBgl{};
    rhi::BindGroupLayoutHandle meshBgl{};
    rhi::PipelineLayoutHandle quadPipeLayout{};
    rhi::PipelineLayoutHandle meshPipeLayout{};
    rhi::ShaderModuleHandle quadVs{};
    rhi::ShaderModuleHandle quadFs{};
    rhi::ShaderModuleHandle meshVs{};
    rhi::ShaderModuleHandle meshFs{};
    rhi::RenderPipelineHandle quadPipeline{};
    rhi::RenderPipelineHandle meshPipeline{};
    rhi::BufferHandle instanceGpuBuf{};
    rhi::BufferHandle unitQuadGpuBuf{};
    rhi::BufferHandle meshVertGpuBuf{};
    rhi::BufferHandle meshIdxGpuBuf{};
    rhi::BindGroupHandle batchBindGroups[32]{};
    uint32_t batchBindGroupCount = 0u;
    ui::DynamicGlyphAtlas glyphAtlas;

    explicit GpuFrameResources(rhi::IDevice& dev) noexcept : device(dev) {}
    GpuFrameResources(const GpuFrameResources&) = delete;
    GpuFrameResources& operator=(const GpuFrameResources&) = delete;

    [[nodiscard]] rhi::TextureViewHandle ViewForTexture(rhi::TextureHandle tex) const noexcept {
        if (tex == atlasATex) {
            return atlasAView;
        }
        if (tex == atlasBTex) {
            return atlasBView;
        }
        if (tex == particleTex) {
            return particleView;
        }
        if (tex == trailTex) {
            return trailView;
        }
        if (tex == glyphAtlas.GetPageInfo(0u).rhiTexture) {
            return glyphView;
        }
        return atlasAView;
    }

    Result<void> Release() noexcept {
        Result<void> status = Result<void>::Success();
        auto keep = [&](Result<void> r) {
            if (status.IsOk() && r.IsErr()) {
                status = r;
            }
        };
        for (uint32_t i = 0; i < batchBindGroupCount; ++i) {
            if (batchBindGroups[i].IsValid()) {
                keep(device.DestroyBindGroup(batchBindGroups[i]));
                batchBindGroups[i] = rhi::BindGroupHandle{};
            }
        }
        batchBindGroupCount = 0u;
        if (meshIdxGpuBuf.IsValid()) {
            keep(device.DestroyBuffer(meshIdxGpuBuf));
        }
        if (meshVertGpuBuf.IsValid()) {
            keep(device.DestroyBuffer(meshVertGpuBuf));
        }
        if (unitQuadGpuBuf.IsValid()) {
            keep(device.DestroyBuffer(unitQuadGpuBuf));
        }
        if (instanceGpuBuf.IsValid()) {
            keep(device.DestroyBuffer(instanceGpuBuf));
        }
        if (meshPipeline.IsValid()) {
            keep(device.DestroyRenderPipeline(meshPipeline));
        }
        if (quadPipeline.IsValid()) {
            keep(device.DestroyRenderPipeline(quadPipeline));
        }
        if (meshFs.IsValid()) {
            keep(device.DestroyShaderModule(meshFs));
        }
        if (meshVs.IsValid()) {
            keep(device.DestroyShaderModule(meshVs));
        }
        if (quadFs.IsValid()) {
            keep(device.DestroyShaderModule(quadFs));
        }
        if (quadVs.IsValid()) {
            keep(device.DestroyShaderModule(quadVs));
        }
        if (meshPipeLayout.IsValid()) {
            keep(device.DestroyPipelineLayout(meshPipeLayout));
        }
        if (quadPipeLayout.IsValid()) {
            keep(device.DestroyPipelineLayout(quadPipeLayout));
        }
        if (meshBgl.IsValid()) {
            keep(device.DestroyBindGroupLayout(meshBgl));
        }
        if (quadBgl.IsValid()) {
            keep(device.DestroyBindGroupLayout(quadBgl));
        }
        if (nearestSampler.IsValid()) {
            keep(device.DestroySampler(nearestSampler));
        }
        if (glyphView.IsValid()) {
            keep(device.DestroyTextureView(glyphView));
        }
        glyphAtlas.Shutdown();
        if (trailView.IsValid()) {
            keep(device.DestroyTextureView(trailView));
        }
        if (trailTex.IsValid()) {
            keep(device.DestroyTexture(trailTex));
        }
        if (particleView.IsValid()) {
            keep(device.DestroyTextureView(particleView));
        }
        if (particleTex.IsValid()) {
            keep(device.DestroyTexture(particleTex));
        }
        if (atlasBView.IsValid()) {
            keep(device.DestroyTextureView(atlasBView));
        }
        if (atlasBTex.IsValid()) {
            keep(device.DestroyTexture(atlasBTex));
        }
        if (atlasAView.IsValid()) {
            keep(device.DestroyTextureView(atlasAView));
        }
        if (atlasATex.IsValid()) {
            keep(device.DestroyTexture(atlasATex));
        }
        if (colorView.IsValid()) {
            keep(device.DestroyTextureView(colorView));
        }
        if (colorTex.IsValid()) {
            keep(device.DestroyTexture(colorTex));
        }
        keep(device.WaitIdle());
        return status;
    }
};

template <class Device>
inline Result<void> RenderCaptureToBuffer(Device& device, AllocatorContext alloc, CaptureMode mode, uint32_t slotIndex,
                                          Span<uint8_t> outPixels, bool emitCaptureLine,
                                          Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>),
                                          bool (*checkGlClean)(Device&, const char*) = nullptr) noexcept {
    GpuFrameResources res(device);
    // WebGL2Device CopyBufferToTexture uploads top-row-first (storedTopRowFirst=true, row 0 = v=0.0).
    const bool bottomLeft = false;
    const OfflineShaderSet shaders = OfflineShaders();

    auto createTexAndView = [&](const char* label, uint32_t w, uint32_t h, rhi::TextureUsage usage,
                                rhi::TextureHandle& outTex, rhi::TextureViewHandle& outView) -> Result<void> {
        rhi::TextureDesc td;
        td.label = StringView(label);
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{w, h, 1u};
        td.mipLevels = 1u;
        td.usage = usage;
        Result<void> s = TakeHandle(device.CreateTexture(td), outTex);
        if (s.IsOk()) {
            rhi::TextureViewDesc tvd;
            tvd.label = StringView(label);
            s = TakeHandle(device.CreateTextureView(outTex, tvd), outView);
        }
        return s;
    };

    Result<void> step = createTexAndView("Render2DGpu.Color", kWidth, kHeight,
                                         rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc,
                                         res.colorTex, res.colorView);
    if (step.IsOk()) {
        step = createTexAndView("Render2DGpu.AtlasA", 96u, 96u,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, res.atlasATex, res.atlasAView);
    }
    if (step.IsOk()) {
        step = createTexAndView("Render2DGpu.AtlasB", 48u, 48u,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, res.atlasBTex, res.atlasBView);
    }
    if (step.IsOk()) {
        step = createTexAndView("Render2DGpu.Particle", 32u, 32u,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, res.particleTex,
                                res.particleView);
    }
    if (step.IsOk()) {
        step = createTexAndView("Render2DGpu.Trail", 16u, 16u,
                                rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, res.trailTex, res.trailView);
    }

    // Upload RGBA8 textures
    if (step.IsOk()) {
        uint8_t px96[96u * 96u * 4u];
        BuildAtlasAPixels(px96, 96u, 96u);
        step = UploadTextureData(device, alloc, res.atlasATex, 96u, 96u, 4u, Span<const uint8_t>(px96, sizeof(px96)));
        if (step.IsOk()) {
            uint8_t px48[48u * 48u * 4u];
            BuildAtlasBPixels(px48, 48u, 48u);
            step = UploadTextureData(device, alloc, res.atlasBTex, 48u, 48u, 4u,
                                     Span<const uint8_t>(px48, sizeof(px48)));
        }
    }
    if (step.IsOk()) {
        uint8_t px32[32u * 32u * 4u];
        BuildParticleAtlasPixels(px32, 32u, 32u);
        step = UploadTextureData(device, alloc, res.particleTex, 32u, 32u, 4u,
                                 Span<const uint8_t>(px32, sizeof(px32)));
    }
    if (step.IsOk()) {
        uint8_t px16[16u * 16u * 4u];
        BuildTrailTexturePixels(px16, 16u, 16u);
        step = UploadTextureData(device, alloc, res.trailTex, 16u, 16u, 4u, Span<const uint8_t>(px16, sizeof(px16)));
    }

    // Initialize real DynamicGlyphAtlas attached to the hardware IDevice (Format::R8Unorm)
    ui::DesktopGlyphRasterizer rasterizer;
    if (step.IsOk()) {
        ui::GlyphAtlasConfig atlasCfg{};
        atlasCfg.pageWidth = 128u;
        atlasCfg.pageHeight = 128u;
        atlasCfg.maxPages = 2u;
        atlasCfg.paddingPx = 1u;
        step = res.glyphAtlas.Initialize(alloc, atlasCfg, &device);
    }
    rhi::TextureHandle glyphTex{};
    if (step.IsOk()) {
        glyphTex = res.glyphAtlas.GetPageInfo(0u).rhiTexture;
        // Full-page zero initialization first so Vulkan marks the R8Unorm image valid before partial dirty uploads.
        uint8_t zeros[128u * 128u];
        memset(zeros, 0, sizeof(zeros));
        step = UploadTextureData(device, alloc, glyphTex, 128u, 128u, 1u, Span<const uint8_t>(zeros, sizeof(zeros)));
    }
    if (step.IsOk()) {
        rhi::TextureViewDesc gvd;
        gvd.label = StringView("Render2DGpu.GlyphView");
        step = TakeHandle(device.CreateTextureView(glyphTex, gvd), res.glyphView);
    }

    // Sampler, BindGroupLayouts, PipelineLayouts, Shaders, Pipelines
    if (step.IsOk()) {
        rhi::SamplerDesc sd{};
        sd.magFilter = rhi::FilterMode::Nearest;
        sd.minFilter = rhi::FilterMode::Nearest;
        sd.mipmapFilter = rhi::FilterMode::Nearest;
        sd.addressU = rhi::AddressMode::ClampToEdge;
        sd.addressV = rhi::AddressMode::ClampToEdge;
        sd.addressW = rhi::AddressMode::ClampToEdge;
        step = TakeHandle(device.CreateSampler(sd), res.nearestSampler);
    }
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry quadEntries[8] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {2u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {3u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {4u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {5u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {6u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {7u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        step = TakeHandle(
            device.CreateBindGroupLayout({StringView("Quad2DBgl"), 0u, Span<const rhi::BindingLayoutEntry>(quadEntries, 8u)}),
            res.quadBgl);
    }
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry meshEntries[2] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        step = TakeHandle(
            device.CreateBindGroupLayout({StringView("Mesh2DBgl"), 0u, Span<const rhi::BindingLayoutEntry>(meshEntries, 2u)}),
            res.meshBgl);
    }
    if (step.IsOk()) {
        step = TakeHandle(device.CreatePipelineLayout({StringView("Quad2DPL"), Span<const rhi::BindGroupLayoutHandle>(&res.quadBgl, 1u)}),
                          res.quadPipeLayout);
    }
    if (step.IsOk()) {
        step = TakeHandle(device.CreatePipelineLayout({StringView("Mesh2DPL"), Span<const rhi::BindGroupLayoutHandle>(&res.meshBgl, 1u)}),
                          res.meshPipeLayout);
    }
    if (step.IsOk()) {
        step = TakeHandle(device.CreateShaderModule({StringView("quad2d.vs"), rhi::ShaderStage::Vertex, "main", shaders.quad[0]}),
                          res.quadVs);
    }
    if (step.IsOk()) {
        step = TakeHandle(device.CreateShaderModule({StringView("quad2d.fs"), rhi::ShaderStage::Fragment, "main", shaders.quad[1]}),
                          res.quadFs);
    }
    if (step.IsOk()) {
        step = TakeHandle(device.CreateShaderModule({StringView("mesh2d.vs"), rhi::ShaderStage::Vertex, "main", shaders.mesh[0]}),
                          res.meshVs);
    }
    if (step.IsOk()) {
        step = TakeHandle(device.CreateShaderModule({StringView("mesh2d.fs"), rhi::ShaderStage::Fragment, "main", shaders.mesh[1]}),
                          res.meshFs);
    }
    if (step.IsOk()) {
        const rhi::VertexBufferLayout quadVbs[2] = {
            {0u, sizeof(GpuInstance2D), true},
            {1u, 16u, false},
        };
        const rhi::VertexAttribute quadAttrs[5] = {
            {0u, 0u, rhi::VertexFormat::Float32x4, 0u},
            {1u, 0u, rhi::VertexFormat::Float32x4, 16u},
            {2u, 0u, rhi::VertexFormat::Float32x4, 32u},
            {3u, 0u, rhi::VertexFormat::Float32x4, 48u},
            {4u, 1u, rhi::VertexFormat::Float32x4, 0u},
        };
        rhi::ColorTargetState target{};
        target.format = rhi::Format::RGBA8Unorm;
        target.blend.enabled = true;
        target.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        target.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        rhi::RenderPipelineDesc rpd{};
        rpd.label = StringView("Quad2DPipeline");
        rpd.layout = res.quadPipeLayout;
        rpd.vertexShader = res.quadVs;
        rpd.fragmentShader = res.quadFs;
        rpd.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(quadVbs, 2u);
        rpd.vertexLayout.attributes = Span<const rhi::VertexAttribute>(quadAttrs, 5u);
        rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        rpd.primitive.cullMode = rhi::CullMode::None;
        rpd.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
        step = TakeHandle(device.CreateRenderPipeline(rpd), res.quadPipeline);
    }
    if (step.IsOk()) {
        const rhi::VertexBufferLayout meshVb{0u, sizeof(GpuVertex2D), false};
        const rhi::VertexAttribute meshAttrs[2] = {
            {0u, 0u, rhi::VertexFormat::Float32x4, 0u},
            {1u, 0u, rhi::VertexFormat::Float32x4, 16u},
        };
        rhi::ColorTargetState target{};
        target.format = rhi::Format::RGBA8Unorm;
        target.blend.enabled = true;
        target.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        target.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        rhi::RenderPipelineDesc rpd{};
        rpd.label = StringView("Mesh2DPipeline");
        rpd.layout = res.meshPipeLayout;
        rpd.vertexShader = res.meshVs;
        rpd.fragmentShader = res.meshFs;
        rpd.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&meshVb, 1u);
        rpd.vertexLayout.attributes = Span<const rhi::VertexAttribute>(meshAttrs, 2u);
        rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        rpd.primitive.cullMode = rhi::CullMode::None;
        rpd.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
        step = TakeHandle(device.CreateRenderPipeline(rpd), res.meshPipeline);
    }

    // Build 2D scene via real Graphics2D + CanvasComposer + DynamicGlyphAtlas + VfxSystem + Batcher2D
    render::CanvasComposer composer;
    render::Graphics2D graphics;
    render::Batcher2D batcher;
    vfx::VfxSystem vfxSystem;
    vfx::VfxSystem screenVfxSystem;
    vfx::adapter2d::CanvasQuadOutput2D quadOut;
    vfx::adapter2d::CanvasTrailOutput2D trailOut;
    uint64_t vfxFingerprint = 0u;
    uint32_t glyphDirtyUploads = 0u;
    uint32_t glyphRasterized = 0u;

    if (step.IsOk()) {
        step = composer.RegisterWorldCanvas(1u, 1u, render::kWorldCanvasDefaultOrder);
    }
    if (step.IsOk()) {
        step = composer.RegisterScreenCanvas(2u, 1u, render::kScreenCanvasDefaultOrder);
    }
    if (step.IsOk()) {
        step = graphics.Initialize(alloc, 2048u, 1024u, 2048u);
    }
    if (step.IsOk()) {
        step = batcher.Initialize(alloc, 2048u, 1024u, 2048u);
    }
    if (step.IsOk()) {
        graphics.BeginFrame();
        graphics.SetDefaultPipelines(res.quadPipeline, res.meshPipeline);
        graphics.SetDefaultSampler(res.nearestSampler);
        graphics.SetWhiteTexture(res.atlasATex);
    }

    if (step.IsOk() && mode == CaptureMode::MixedScene) {
        // 1. WorldCanvas sprites (multi-texture 4-slot packing + alpha overlap + rotated sprite)
        step = composer.ActivateCanvas(graphics, 1u);
        render::DrawSubmitOptions spriteOpts{};
        spriteOpts.pipeline = res.quadPipeline;
        spriteOpts.sampler = res.nearestSampler;
        spriteOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        spriteOpts.sortingLayer = 0;
        spriteOpts.zIndex = 0;

        if (step.IsOk()) {
            // Sprite 1: Atlas A tile 0 (crimson/gold checker) [16..64, 16..64]
            step = graphics.DrawImage(res.atlasATex, Rect2{Vec2(0.0f, 0.0f), Vec2(0.5f, 0.5f)},
                                      Rect2{Vec2(16.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.6f,
                                      render::PackRGBA8(255u, 255u, 255u, 255u), spriteOpts);
        }
        if (step.IsOk()) {
            // Sprite 2: Atlas B full emblem [80..128, 16..64] -> packs into slot 1 of SAME batch!
            step = graphics.DrawImage(res.atlasBTex, Rect2{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)},
                                      Rect2{Vec2(80.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.6f,
                                      render::PackRGBA8(255u, 255u, 255u, 255u), spriteOpts);
        }
        if (step.IsOk()) {
            // Sprite 3: Atlas A tile 1 semi-transparent overlap [48..96, 36..84] (alpha 144)
            step = graphics.DrawImage(res.atlasATex, Rect2{Vec2(0.5f, 0.0f), Vec2(0.5f, 0.5f)},
                                      Rect2{Vec2(48.0f, 36.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.55f,
                                      render::PackRGBA8(255u, 255u, 255u, 144u), spriteOpts);
        }
        if (step.IsOk()) {
            // Sprite 4: Atlas A tile 2 rotated [center (196, 44), 36x36, rot=0.35 rad]
            step = graphics.DrawImage(res.atlasATex, Rect2{Vec2(0.0f, 0.5f), Vec2(0.5f, 0.5f)},
                                      Rect2{Vec2(178.0f, 26.0f), Vec2(36.0f, 36.0f)}, 0.35f, 0.52f,
                                      render::PackRGBA8(255u, 255u, 255u, 255u), spriteOpts);
        }

        // 2. Real VFX2D WorldCanvas emitter (ribbon trail + SubUV particles) + ScreenCanvas clipped emitter
        if (step.IsOk()) {
            step = vfxSystem.Initialize(alloc, device.GetCaps(), 16u);
        }
        if (step.IsOk()) {
            step = screenVfxSystem.Initialize(alloc, device.GetCaps(), 16u);
        }
        if (step.IsOk()) {
            step = quadOut.Initialize(alloc, 128u);
        }
        if (step.IsOk()) {
            step = trailOut.Initialize(alloc, 64u);
        }
        if (step.IsOk()) {
            step = vfxSystem.RegisterOutput(&quadOut);
        }
        if (step.IsOk()) {
            step = vfxSystem.RegisterOutput(&trailOut);
        }
        if (step.IsOk()) {
            step = screenVfxSystem.RegisterOutput(&quadOut);
        }
        vfx::EffectInstanceHandle worldFxId{};
        vfx::EffectInstanceHandle screenFxId{};
        if (step.IsOk()) {
            const vfx::EmitterDesc worldEm = MakeWorldVfxEmitter();
            const vfx::EffectAssetDesc worldAssetDesc{UINT64_C(0x4001), Span<const vfx::EmitterDesc>(&worldEm, 1u)};
            Result<vfx::CompiledEffectAsset> compiledWorld = vfx::CompileEffectAsset(worldAssetDesc, alloc);
            if (compiledWorld.IsErr()) {
                step = compiledWorld.GetError();
            } else {
                step = TakeHandle(
                    vfxSystem.SpawnEffect(compiledWorld.Value(), 1u, vfx::Vec3(24.0f, 132.0f, 0.0f)),
                    worldFxId);
            }
        }
        if (step.IsOk()) {
            const vfx::EmitterDesc screenEm = MakeScreenClippedVfxEmitter();
            const vfx::EffectAssetDesc screenAssetDesc{UINT64_C(0x4002), Span<const vfx::EmitterDesc>(&screenEm, 1u)};
            Result<vfx::CompiledEffectAsset> compiledScreen = vfx::CompileEffectAsset(screenAssetDesc, alloc);
            if (compiledScreen.IsErr()) {
                step = compiledScreen.GetError();
            } else {
                step = TakeHandle(
                    screenVfxSystem.SpawnEffect(compiledScreen.Value(), 1u, vfx::Vec3(194.0f, 136.0f, 0.0f)),
                    screenFxId);
            }
        }
        if (step.IsOk()) {
            // Deterministically advance 12 fixed steps while sweeping the world emitter horizontally
            for (uint32_t tick = 0u; tick < 12u && step.IsOk(); ++tick) {
                const float x = 24.0f + static_cast<float>(tick) * 9.0f;
                const float y = 132.0f + ((tick & 1u) ? -4.0f : 4.0f);
                step = vfxSystem.SetEffectTransform(worldFxId, vfx::Vec3(x, y, 0.0f), 0.0f, Vec2(1.0f, 1.0f));
                if (step.IsOk()) {
                    step = vfxSystem.StepFixed(1u, 1.0f / 60.0f);
                }
                if (step.IsOk()) {
                    step = screenVfxSystem.StepFixed(1u, 1.0f / 60.0f);
                }
            }
            vfxFingerprint = vfxSystem.ComputeStateFingerprint(screenVfxSystem.ComputeStateFingerprint());
        }
        // Extract WorldCanvas VFX (trail + particles, worldKey=1)
        vfx::adapter2d::Canvas2DExtractionContext domainCtx{};
        domainCtx.graphics = &graphics;
        domainCtx.composer = &composer;
        domainCtx.worldCanvasId = 1u;
        domainCtx.screenCanvasId = 2u;
        domainCtx.fallbackTexture = res.particleTex;
        domainCtx.fallbackSampler = res.nearestSampler;
        domainCtx.fallbackInstancedPipeline = res.quadPipeline;
        domainCtx.fallbackMeshPipeline = res.meshPipeline;

        if (step.IsOk()) {
            vfx::RenderExtractionContext extractCtx{};
            extractCtx.viewportId = 1u;
            extractCtx.worldKey = 1u;
            extractCtx.userData = &domainCtx;
            step = vfxSystem.Extract(extractCtx);
        }

        // 3. ScreenCanvas HUD + DynamicGlyphAtlas CJK/ASCII text + overlapping text + hardware clipped region + embedded VFX
        if (step.IsOk()) {
            step = composer.ActivateCanvas(graphics, 2u);
        }
        if (step.IsOk()) {
            render::DrawSubmitOptions hudOpts{};
            hudOpts.pipeline = res.quadPipeline;
            hudOpts.sampler = res.nearestSampler;
            hudOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
            hudOpts.sortingLayer = 0;
            hudOpts.zIndex = 0;
            // Translucent HUD backdrop panel [8..248, 178..248]
            step = graphics.DrawRect(Rect2{Vec2(8.0f, 178.0f), Vec2(240.0f, 70.0f)},
                                     render::PackRGBA8(18u, 30u, 52u, 224u), 0.0f, 0.2f, hudOpts);
        }
        if (step.IsOk()) {
            res.glyphAtlas.BeginFrame(1u);
            // Main HUD ASCII + CJK text: "Nova2D 字体"
            const uint32_t hudAscii[7] = {'N', 'o', 'v', 'a', '2', 'D', ' '};
            const uint32_t hudCjk[2] = {0x5B57u, 0x4F53u}; // "字体"
            const uint32_t hudTofu[1] = {0xE001u};          // Unmapped PUA -> tofu placeholder
            const uint32_t overlayText[2] = {0x5B57u, 'A'}; // "字A" overlapping WorldCanvas area

            step = EmitGlyphRun(graphics, res.glyphAtlas, rasterizer, glyphTex, res.quadPipeline, res.nearestSampler,
                                Span<const uint32_t>(hudAscii, 7u), 20.0f, 212.0f, 22u,
                                render::PackRGBA8(255u, 240u, 96u, 255u), 0, 1, alloc);
            if (step.IsOk()) {
                step = EmitGlyphRun(graphics, res.glyphAtlas, rasterizer, glyphTex, res.quadPipeline, res.nearestSampler,
                                    Span<const uint32_t>(hudCjk, 2u), 116.0f, 212.0f, 22u,
                                    render::PackRGBA8(96u, 248u, 255u, 255u), 0, 1, alloc);
            }
            if (step.IsOk()) {
                step = EmitGlyphRun(graphics, res.glyphAtlas, rasterizer, glyphTex, res.quadPipeline, res.nearestSampler,
                                    Span<const uint32_t>(hudTofu, 1u), 172.0f, 212.0f, 22u,
                                    render::PackRGBA8(255u, 104u, 104u, 255u), 0, 1, alloc);
            }
            if (step.IsOk()) {
                // Text directly overlaid onto WorldCanvas sprite/particle overlap band
                step = EmitGlyphRun(graphics, res.glyphAtlas, rasterizer, glyphTex, res.quadPipeline, res.nearestSampler,
                                    Span<const uint32_t>(overlayText, 2u), 56.0f, 76.0f, 20u,
                                    render::PackRGBA8(255u, 255u, 255u, 255u), 0, 1, alloc);
            }
            if (step.IsOk()) {
                rhi::SubmissionToken glyphToken{};
                const Result<uint32_t> flushed = res.glyphAtlas.FlushDirtyUploads(&glyphToken);
                if (flushed.IsErr()) {
                    step = flushed.GetError();
                } else {
                    glyphDirtyUploads = flushed.Value();
                    glyphRasterized = static_cast<uint32_t>(res.glyphAtlas.Stats().glyphsRasterized);
                    step = device.WaitIdle();
                }
            }
        }
        // Hardware scissor-clipped HUD panel + embedded ScreenCanvas VFX2D particles
        if (step.IsOk()) {
            step = graphics.PushClipRect(rhi::Rect2D{156, 108, 76u, 56u});
        }
        if (step.IsOk()) {
            render::DrawSubmitOptions clipOpts{};
            clipOpts.pipeline = res.quadPipeline;
            clipOpts.sampler = res.nearestSampler;
            clipOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
            clipOpts.sortingLayer = 0;
            clipOpts.zIndex = 2;
            // Deliberately wider than clip rect [140..244, 96..172] so outside pixels MUST be clipped!
            step = graphics.DrawRect(Rect2{Vec2(140.0f, 96.0f), Vec2(104.0f, 76.0f)},
                                     render::PackRGBA8(192u, 48u, 144u, 255u), 0.0f, 0.16f, clipOpts);
        }
        if (step.IsOk()) {
            vfx::RenderExtractionContext extractCtx{};
            extractCtx.viewportId = 1u;
            extractCtx.worldKey = 1u;
            extractCtx.userData = &domainCtx;
            step = screenVfxSystem.Extract(extractCtx);
        }
        if (step.IsOk()) {
            step = graphics.PopClipRect();
        }
    } else if (step.IsOk() && mode == CaptureMode::SameTexture1K) {
        // 1,000 same-texture sprites (40x25 grid) -> MUST compile to 1 single hardware draw call (<= 5)!
        step = composer.ActivateCanvas(graphics, 1u);
        render::DrawSubmitOptions opts{};
        opts.pipeline = res.quadPipeline;
        opts.sampler = res.nearestSampler;
        opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        opts.sortingLayer = 0;
        opts.zIndex = 0;

        for (uint32_t row = 0u; row < 25u && step.IsOk(); ++row) {
            for (uint32_t col = 0u; col < 40u && step.IsOk(); ++col) {
                const uint32_t tile = (row + col) & 3u;
                // Sample a 5x8 texel patch from each 48x48 quadrant of the 96x96 AtlasA (1:1 texel-center alignment).
                const float baseU = ((tile & 1u) ? 56.0f : 8.0f) / 96.0f;
                const float baseV = ((tile & 2u) ? 56.0f : 8.0f) / 96.0f;
                const float x = 8.0f + static_cast<float>(col) * 6.0f;
                const float y = 8.0f + static_cast<float>(row) * 9.0f;
                const uint8_t cr = static_cast<uint8_t>(160u + (col * 2u));
                const uint8_t cg = static_cast<uint8_t>(140u + (row * 4u));
                step = graphics.DrawImage(res.atlasATex, Rect2{Vec2(baseU, baseV), Vec2(5.0f / 96.0f, 8.0f / 96.0f)},
                                          Rect2{Vec2(x, y), Vec2(5.0f, 8.0f)}, 0.0f, 0.5f,
                                          render::PackRGBA8(cr, cg, 240u, 255u), opts);
            }
        }
    } else if (step.IsOk() && mode == CaptureMode::MultiFrameQuadParity) {
        // Deterministic multi-atlas + alpha + rotated + scissor-clipped 64-quad scene (2 instanced draws, != 1000).
        step = composer.ActivateCanvas(graphics, 1u);
        render::DrawSubmitOptions opts{};
        opts.pipeline = res.quadPipeline;
        opts.sampler = res.nearestSampler;
        opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        opts.sortingLayer = 0;
        opts.zIndex = 0;

        for (uint32_t i = 0u; i < 32u && step.IsOk(); ++i) {
            const rhi::TextureHandle tex = (i & 1u) == 0u ? res.atlasATex : res.atlasBTex;
            const Rect2 uv = (i & 1u) == 0u ? Rect2{Vec2(0.0f, 0.0f), Vec2(0.5f, 0.5f)}
                                            : Rect2{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
            const float x = 16.0f + static_cast<float>((i % 8u) * 28u);
            const float y = 16.0f + static_cast<float>((i / 8u) * 28u);
            const float rot = (i % 4u == 3u) ? 0.30f : 0.0f;
            const uint8_t alpha = (i % 3u == 2u) ? 180u : 255u;
            step = graphics.DrawImage(tex, uv, Rect2{Vec2(x, y), Vec2(24.0f, 24.0f)}, rot, 0.5f,
                                      render::PackRGBA8(255u, 255u, 255u, alpha), opts);
        }
        if (step.IsOk()) {
            step = graphics.PushClipRect(rhi::Rect2D{32, 136, 192u, 96u});
        }
        for (uint32_t i = 0u; i < 32u && step.IsOk(); ++i) {
            const rhi::TextureHandle tex = (i & 1u) == 0u ? res.atlasBTex : res.atlasATex;
            const Rect2 uv = (i & 1u) == 0u ? Rect2{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)}
                                            : Rect2{Vec2(0.5f, 0.0f), Vec2(0.5f, 0.5f)};
            const float x = 16.0f + static_cast<float>((i % 8u) * 28u);
            const float y = 128.0f + static_cast<float>((i / 8u) * 28u);
            step = graphics.DrawImage(tex, uv, Rect2{Vec2(x, y), Vec2(24.0f, 24.0f)}, 0.0f, 0.3f,
                                      render::PackRGBA8(240u, 220u, 255u, 220u), opts);
        }
        if (step.IsOk()) {
            step = graphics.PopClipRect();
        }
    }

    // Compile batches via real Batcher2D
    if (step.IsOk()) {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 4u;
        bcfg.uploadChunkBytes = 4u * 1024u * 1024u;
        step = batcher.Compile(graphics, bcfg);
    }

    // Convert attributes once per vertex. Keep the batcher's relative indices for hardware indexed draws.
    Array<GpuInstance2D> gpuInstances(alloc);
    Array<GpuVertex2D> gpuVertices(alloc);
    const Span<const render::Instance2D> srcInsts = batcher.UploadInstances();
    const Span<const render::Vertex2D> srcVerts = batcher.MergedVertices();
    const Span<const uint16_t> srcIdx16 = batcher.MergedIndices16();
    const Span<const render::DrawBatch2D> batches = batcher.Batches();

    if (step.IsOk()) {
        if (!gpuInstances.Reserve(srcInsts.Size() > 0u ? srcInsts.Size() : 1u) ||
            !gpuVertices.Reserve(srcVerts.Size() > 0u ? srcVerts.Size() : 1u)) {
            step = Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render2DGpu"),
                                               StringView("GPU stream reserve failed"), 2u});
        }
    }
    if (step.IsOk()) {
        for (size_t i = 0; i < srcInsts.Size(); ++i) {
            const render::Instance2D& s = srcInsts[i];
            GpuInstance2D g{};
            g.x = s.x;
            g.y = s.y;
            g.sx = s.sx;
            g.sy = s.sy;
            g.rotation = s.rotation;
            g.zDepth = s.zDepth;
            g.texSlot = static_cast<float>(render::UnpackInstanceTexSlot(s.packedFlags));
            g.shapeType = static_cast<float>(static_cast<uint32_t>(render::UnpackInstanceShapeType(s.packedFlags)));
            g.r = static_cast<float>(render::UnpackColorR(s.colorRGBA)) / 255.0f;
            g.g = static_cast<float>(render::UnpackColorG(s.colorRGBA)) / 255.0f;
            g.b = static_cast<float>(render::UnpackColorB(s.colorRGBA)) / 255.0f;
            g.a = static_cast<float>(render::UnpackColorA(s.colorRGBA)) / 255.0f;
            g.u0 = s.u0;
            g.u1 = s.u1;
            g.v0 = bottomLeft ? (1.0f - s.v0) : s.v0;
            g.v1 = bottomLeft ? (1.0f - s.v1) : s.v1;
            (void)gpuInstances.TryPushBack(g);
        }
        for (size_t i = 0; i < srcVerts.Size(); ++i) {
            const render::Vertex2D& v = srcVerts[i];
            GpuVertex2D g{};
            g.x = v.x;
            g.y = v.y;
            g.u = v.u;
            g.v = bottomLeft ? (1.0f - v.v) : v.v;
            g.r = static_cast<float>(render::UnpackColorR(v.colorRGBA)) / 255.0f;
            g.g = static_cast<float>(render::UnpackColorG(v.colorRGBA)) / 255.0f;
            g.b = static_cast<float>(render::UnpackColorB(v.colorRGBA)) / 255.0f;
            g.a = static_cast<float>(render::UnpackColorA(v.colorRGBA)) / 255.0f;
            (void)gpuVertices.TryPushBack(g);
        }
        for (size_t bi = 0; bi < batches.Size() && step.IsOk(); ++bi) {
            const render::DrawBatch2D& b = batches[bi];
            if (b.kind == render::Draw2DKind::InstancedQuad48B) continue;
            if (b.kind != render::Draw2DKind::IndexedMesh20B || b.usesExternalGpuBuffers ||
                b.indexFormat != rhi::IndexFormat::Uint16) {
                step = Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Render2DGpu"),
                                                   StringView("expected an internal Uint16 trail mesh"), static_cast<uint32_t>(bi)});
                break;
            }
            if (b.firstVertex > srcVerts.Size() || b.vertexCount > srcVerts.Size() - b.firstVertex ||
                b.firstElement > srcIdx16.Size() || b.elementCount > srcIdx16.Size() - b.firstElement) {
                step = Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render2DGpu"),
                                                   StringView("invalid trail buffer range"), static_cast<uint32_t>(bi)});
                break;
            }
            for (uint32_t k = 0; k < b.elementCount; ++k) {
                if (srcIdx16[b.firstElement + k] >= b.vertexCount) {
                    step = Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render2DGpu"),
                                                       StringView("trail index out of bounds"), k});
                    break;
                }
            }
        }
    }

    // Create and upload static 6-vertex unit quad buffer (slot 1, per-vertex) + GPU instance/mesh buffers
    if (step.IsOk()) {
        const float unitQuad[6][4] = {
            {0.0f, 0.0f, 0.0f, 0.0f},
            {1.0f, 0.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f, 0.0f},
            {1.0f, 0.0f, 0.0f, 0.0f},
            {1.0f, 1.0f, 0.0f, 0.0f},
        };
        rhi::BufferDesc qbd{};
        qbd.label = StringView("Render2DGpu.UnitQuad");
        qbd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        qbd.memory = rhi::MemoryType::CPUToGPU;
        qbd.size = sizeof(unitQuad);
        step = TakeHandle(device.CreateBuffer(qbd), res.unitQuadGpuBuf);
        if (step.IsOk()) {
            step = device.WriteBuffer(
                res.unitQuadGpuBuf, 0u,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(unitQuad), sizeof(unitQuad)));
        }
    }
    if (step.IsOk() && !gpuInstances.IsEmpty()) {
        rhi::BufferDesc bd{};
        bd.label = StringView("Render2DGpu.Instances");
        bd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        bd.size = gpuInstances.Size() * sizeof(GpuInstance2D);
        step = TakeHandle(device.CreateBuffer(bd), res.instanceGpuBuf);
        if (step.IsOk()) {
            step = device.WriteBuffer(
                res.instanceGpuBuf, 0u,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(gpuInstances.Data()), bd.size));
        }
    }
    if (step.IsOk() && !gpuVertices.IsEmpty()) {
        rhi::BufferDesc vbd{};
        vbd.label = StringView("Render2DGpu.MeshVerts");
        vbd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        vbd.memory = rhi::MemoryType::CPUToGPU;
        vbd.size = gpuVertices.Size() * sizeof(GpuVertex2D);
        step = TakeHandle(device.CreateBuffer(vbd), res.meshVertGpuBuf);
        if (step.IsOk()) {
            step = device.WriteBuffer(
                res.meshVertGpuBuf, 0u,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(gpuVertices.Data()), vbd.size));
        }
    }

    if (step.IsOk() && srcIdx16.Size() != 0u) {
        rhi::BufferDesc ibd{};
        ibd.label = StringView("Render2DGpu.MeshIndices");
        ibd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        ibd.memory = rhi::MemoryType::CPUToGPU;
        ibd.size = srcIdx16.Size() * sizeof(uint16_t);
        step = TakeHandle(device.CreateBuffer(ibd), res.meshIdxGpuBuf);
        if (step.IsOk()) {
            step = device.WriteBuffer(
                res.meshIdxGpuBuf, 0u,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(srcIdx16.Data()), ibd.size));
        }
    }

    // Build per-batch bind groups and encode the render pass directly from Batcher2D::Batches()
    uint32_t gpuDrawCalls = 0u;
    uint32_t gpuInstancedDraws = 0u;
    uint32_t gpuMeshDraws = 0u;
    uint32_t indexedDraws = 0u;
    if (step.IsOk()) {
        rhi::CommandEncoder enc;
        step = enc.Initialize(device, alloc, {});
        if (step.IsOk()) {
            rhi::RenderPassColorAttachment colorAtt{};
            colorAtt.view = res.colorView;
            colorAtt.loadOp = rhi::LoadOp::Clear;
            colorAtt.storeOp = rhi::StoreOp::Store;
            colorAtt.clearValue = rhi::ColorF{0.08f, 0.11f, 0.16f, 1.0f};
            rhi::RenderPassDesc passDesc{};
            passDesc.label = StringView("Render2DGpu.Pass");
            passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
            step = enc.BeginRenderPass(passDesc);
            if (step.IsOk()) {
                step = enc.SetViewport(rhi::ViewportRect{0.0f, 0.0f, static_cast<float>(kWidth),
                                                         static_cast<float>(kHeight), 0.0f, 1.0f});
            }

            const rhi::Rect2D fullScissor{0, 0, kWidth, kHeight};
            for (size_t bi = 0; bi < batches.Size() && step.IsOk(); ++bi) {
                const render::DrawBatch2D& b = batches[bi];
                if (res.batchBindGroupCount >= 32u) {
                    step = Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Render2DGpu"),
                                                       StringView("batch bind group capacity exceeded"), 3u});
                    break;
                }
                rhi::Rect2D scissor = fullScissor;
                if (b.key.clipStateId != 0u) {
                    const render::ClipState2D* cs = graphics.TryGetClipState(b.key.clipStateId);
                    if (cs == nullptr || cs->empty || cs->rect.width == 0u || cs->rect.height == 0u) {
                        continue;
                    }
                    scissor = cs->rect;
                }
                step = enc.SetScissor(scissor);
                if (step.IsErr()) {
                    break;
                }

                if (b.kind == render::Draw2DKind::InstancedQuad48B) {
                    rhi::TextureViewHandle views[4] = {res.atlasAView, res.atlasAView, res.atlasAView, res.atlasAView};
                    for (uint32_t s = 0u; s < b.textureSlotCount && s < 4u; ++s) {
                        views[s] = res.ViewForTexture(b.textureSlots[s]);
                    }
                    const rhi::BindGroupEntry entries[8] = {
                        {0u, rhi::BindGroupResource::FromTextureView(views[0])},
                        {1u, rhi::BindGroupResource::FromTextureView(views[1])},
                        {2u, rhi::BindGroupResource::FromTextureView(views[2])},
                        {3u, rhi::BindGroupResource::FromTextureView(views[3])},
                        {4u, rhi::BindGroupResource::FromSampler(res.nearestSampler)},
                        {5u, rhi::BindGroupResource::FromSampler(res.nearestSampler)},
                        {6u, rhi::BindGroupResource::FromSampler(res.nearestSampler)},
                        {7u, rhi::BindGroupResource::FromSampler(res.nearestSampler)},
                    };
                    rhi::BindGroupHandle bg{};
                    step = TakeHandle(
                        device.CreateBindGroup({StringView("QuadBG"), res.quadBgl,
                                                Span<const rhi::BindGroupEntry>(entries, 8u)}),
                        bg);
                    if (step.IsOk()) {
                        res.batchBindGroups[res.batchBindGroupCount++] = bg;
                        step = enc.SetPipeline(res.quadPipeline);
                    }
                    if (step.IsOk()) {
                        step = enc.SetBindGroup(0u, bg);
                    }
                    if (step.IsOk()) {
                        const uint64_t byteOff = static_cast<uint64_t>(b.firstElement) * sizeof(GpuInstance2D);
                        step = enc.SetVertexBuffer(0u, res.instanceGpuBuf, byteOff);
                    }
                    if (step.IsOk()) {
                        step = enc.SetVertexBuffer(1u, res.unitQuadGpuBuf, 0u);
                    }
                    if (step.IsOk()) {
                        step = enc.Draw(6u, b.elementCount, 0u, 0u);
                        ++gpuDrawCalls;
                        ++gpuInstancedDraws;
                    }
                } else {
                    const rhi::TextureViewHandle tv = res.trailView;
                    const rhi::BindGroupEntry entries[2] = {
                        {0u, rhi::BindGroupResource::FromTextureView(tv)},
                        {1u, rhi::BindGroupResource::FromSampler(res.nearestSampler)},
                    };
                    rhi::BindGroupHandle bg{};
                    step = TakeHandle(
                        device.CreateBindGroup({StringView("MeshBG"), res.meshBgl,
                                                Span<const rhi::BindGroupEntry>(entries, 2u)}),
                        bg);
                    if (step.IsOk()) {
                        res.batchBindGroups[res.batchBindGroupCount++] = bg;
                        step = enc.SetPipeline(res.meshPipeline);
                    }
                    if (step.IsOk()) {
                        step = enc.SetBindGroup(0u, bg);
                    }
                    if (step.IsOk()) {
                        const uint64_t vOff = static_cast<uint64_t>(b.firstVertex) * sizeof(GpuVertex2D);
                        step = enc.SetVertexBuffer(0u, res.meshVertGpuBuf, vOff);
                    }
                    if (step.IsOk()) {
                        const uint64_t iOff = static_cast<uint64_t>(b.firstElement) * sizeof(uint16_t);
                        step = enc.SetIndexBuffer(res.meshIdxGpuBuf, b.indexFormat, iOff);
                    }
                    if (step.IsOk()) {
                        step = enc.DrawIndexed(b.elementCount, 1u, 0u, 0, 0u);
                    }
                    if (step.IsOk()) {
                        ++gpuDrawCalls;
                        ++gpuMeshDraws;
                    }
                }
            }

            if (step.IsOk()) {
                step = enc.EndRenderPass();
            }
            if (step.IsOk()) {
                Result<rhi::CommandBuffer> cmd = enc.Finish();
                if (cmd.IsErr()) {
                    step = cmd.GetError();
                } else {
                    auto reader = cmd.Value().Reader();
                    rhi::CommandRecordView record;
                    uint32_t indexBindings = 0u;
                    while (reader.Next(record)) {
                        if (record.op == rhi::CommandOp::SetIndexBuffer) ++indexBindings;
                        if (record.op == rhi::CommandOp::DrawIndexed) ++indexedDraws;
                    }
                    if (indexedDraws != gpuMeshDraws || indexBindings != indexedDraws) {
                        step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render2DGpu"),
                                                           StringView("indexed command count mismatch"), indexedDraws});
                    }
                }
                if (step.IsOk()) {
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
    }

    if (step.IsOk()) {
        step = readback(device, res.colorTex, outPixels);
    }

    if (step.IsOk() && checkGlClean != nullptr && !checkGlClean(device, "post_readback")) {
        step = Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Render2DGpu"),
                                           StringView("GL error after readback"), slotIndex});
    }

    if (step.IsOk() && emitCaptureLine) {
        const render::BatchStats& bs = batcher.Stats();
        printf("gpu_capture slot=%u mode=%s items=%u batches=%u gpuDraws=%u instDraws=%u meshDraws=%u "
               "indexedDraws=%u uploadedVerts=%u instances=%u verts=%u indices=%u glyphDirty=%u glyphCount=%u vfxFp=%016" PRIx64
               " orderHash=%016" PRIx64 "\n",
               slotIndex, mode == CaptureMode::MixedScene ? "mixed" : "same_tex_1k", bs.submittedItems, bs.batchCount,
               gpuDrawCalls, gpuInstancedDraws, gpuMeshDraws, indexedDraws, static_cast<uint32_t>(gpuVertices.Size()),
               bs.instanceCount, bs.vertexCount, bs.indexCount,
               glyphDirtyUploads, glyphRasterized, vfxFingerprint, batcher.LastOrderHash());
    }

    const Result<void> released = res.Release();
    if (released.IsOk() && checkGlClean != nullptr && !checkGlClean(device, "post_release")) {
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Render2DGpu"),
                                           StringView("GL error after resource release"), slotIndex});
    }
    if (step.IsErr()) {
        return step;
    }
    return released;
}

template <class Device>
inline Result<void> RenderCapture(Device& device, AllocatorContext alloc, CaptureMode mode, uint32_t slotIndex,
                                  Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>),
                                  bool (*checkGlClean)(Device&, const char*) = nullptr) noexcept {
    return RenderCaptureToBuffer(device, alloc, mode, slotIndex, Span<uint8_t>(gImages[slotIndex], kImageBytes), true,
                                 readback, checkGlClean);
}

template <class Device>
inline bool RunMultiFrameParitySuite(Device& device,
                                     Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>),
                                     bool recovery,
                                     bool (*checkGlClean)(Device&, const char*) = nullptr) noexcept {
    const uint32_t frames = recovery ? 2u : 3u;
    uint8_t scratch[kImageBytes]{};
    uint64_t lastHash = 0u;

    for (uint32_t f = 0u; f < frames; ++f) {
        memset(scratch, 0, sizeof(scratch));
        if (!CheckResult(RenderCaptureToBuffer(device, gHeap.Context(), CaptureMode::MultiFrameQuadParity,
                                               100u + f, Span<uint8_t>(scratch, sizeof(scratch)), false,
                                               readback, checkGlClean),
                         recovery ? "r10_parity_restored" : "r10_parity_initial")) {
            return false;
        }
        if (!CheckDeviceCleanTagged(device, recovery ? "parity_restored" : "parity_initial")) {
            return false;
        }
        if (checkGlClean != nullptr && !checkGlClean(device, recovery ? "parity_restored" : "parity_initial")) {
            return false;
        }

        const uint64_t h = ComputeImageFnv1a64(scratch, sizeof(scratch));
        // Verify clear background & hardware scissor clipping outside clip rect (x=4,y=4 and x=20,y=144).
        const uint8_t* bgPx = &scratch[(4u * kWidth + 4u) * 4u];
        const uint8_t* clipOutLeft = &scratch[(144u * kWidth + 20u) * 4u];
        if (bgPx[0] != 20u || bgPx[1] != 28u || bgPx[2] != 41u || bgPx[3] != 255u ||
            clipOutLeft[0] != 20u || clipOutLeft[1] != 28u || clipOutLeft[2] != 41u || clipOutLeft[3] != 255u) {
            printf("r10_parity_pixel_fail frame=%u recovery=%d\n", f, recovery ? 1 : 0);
            return false;
        }

        if (!recovery && f == 0u) {
            memcpy(gParityRefImage, scratch, sizeof(scratch));
            gParityRefHash = h;
            gHasParityRef = true;
        } else {
            if (!gHasParityRef || h != gParityRefHash || memcmp(gParityRefImage, scratch, sizeof(scratch)) != 0) {
                printf("r10_parity_mismatch frame=%u recovery=%d got=%016" PRIx64 " ref=%016" PRIx64 "\n",
                       f, recovery ? 1 : 0, h, gParityRefHash);
                return false;
            }
        }
        lastHash = h;
    }

    printf("r10_multiframe_parity recovery=%d frames=%u hash=%016" PRIx64 " ok=1\n",
           recovery ? 1 : 0, frames, lastHash);
    return true;
}

template <class Device>
inline bool RunGpuSuite(Device& device, Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>),
                        bool recovery,
                        bool (*checkGlClean)(Device&, const char*) = nullptr) noexcept {
    if (!recovery) {
        if (!CheckResult(RenderCapture(device, gHeap.Context(), CaptureMode::MixedScene, 0u, readback, checkGlClean),
                         "mixed") ||
            !CheckDeviceClean(device)) {
            return false;
        }
        if (!CheckResult(RenderCapture(device, gHeap.Context(), CaptureMode::SameTexture1K, 1u, readback, checkGlClean),
                         "same_tex_1k") ||
            !CheckDeviceClean(device)) {
            return false;
        }
        if (!RunMultiFrameParitySuite(device, readback, false, checkGlClean)) {
            return false;
        }
        return true;
    }
    if (!CheckResult(RenderCapture(device, gHeap.Context(), CaptureMode::MixedScene, 2u, readback, checkGlClean),
                     "restored") ||
        !CheckDeviceClean(device)) {
        return false;
    }
    if (!RunMultiFrameParitySuite(device, readback, true, checkGlClean)) {
        return false;
    }
    const uint64_t h0 = ComputeImageFnv1a64(gImages[0], kImageBytes);
    const uint64_t h2 = ComputeImageFnv1a64(gImages[2], kImageBytes);
    const bool same = (h0 == h2) && (memcmp(gImages[0], gImages[2], kImageBytes) == 0);
    printf("r10_recovery_hash mixed=%016" PRIx64 " restored=%016" PRIx64 " match=%d\n", h0, h2, same ? 1 : 0);
    return same;
}

} // namespace nova::render2d_gpu
