#pragma once

// Shared ADR-0012 zero-STL real-GPU pixel parity scenes + CPU reference rasterizer.
// Compiled identically for BOTH Windows D3D12 (MSVC) and Desktop Chrome WebGL2 (Emscripten).
// Covers P25_audit_report.md §5 open pixel parity items:
//   - V02: Dual custom materials + 48B+4B inline params + 1/3/1 batching + OOB zero-upload
//   - V05: Sprite flipX / logical pivot / 90 deg CW half-res rotated atlas via NSM1/NAT2 + ExtractSpriteGeometry
//   - V06: Nested SortingGroups + semi-transparent interleaving + tie-break + sortAtRoot via SortingDomain2D
//   - V08: Nested stencil / hardware scissor rect / soft-edge mask + stencil exhaustion boundary via MaskSweepResolver2D
//   - V13: 257x129 odd RT 4-corner alignment + isolated premul group alpha 0.375 vs buggy 0.4375 + zero-alpha
//   - V14: 5-pt concave polygon (3 tris, area=12) + mirror + half-size RT + bow-tie reject via GeometryTessellator2D/Painter2D

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "commands/command_encoder.hpp"
#include "device/device_base.hpp"
#include "geometry.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "rhi.hpp"
#include "sequence/array.hpp"
#include "sequence/span.hpp"
#include "sprite_binding_cache.hpp"
#include "sprite_geometry.hpp"
#include "sprite_map_format.hpp"
#include "text/string_view.hpp"

namespace nova::parity {

// ---------------------------------------------------------------------------
// Zero-STL math & color helpers
// ---------------------------------------------------------------------------
[[nodiscard]] inline float Clamp01(float v) noexcept {
    if (v <= 0.0f) return 0.0f;
    if (v >= 1.0f) return 1.0f;
    return v;
}

[[nodiscard]] inline float LerpF(float a, float b, float t) noexcept { return a + (b - a) * t; }

[[nodiscard]] inline float SmoothStepF(float edge0, float edge1, float x) noexcept {
    const float denom = edge1 - edge0;
    const float t = (denom > 0.0f) ? Clamp01((x - edge0) / denom) : (x >= edge1 ? 1.0f : 0.0f);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] inline uint8_t FloatToU8(float v) noexcept {
    const float c = Clamp01(v) * 255.0f + 0.5f;
    if (c >= 255.0f) return 255u;
    if (c <= 0.0f) return 0u;
    return static_cast<uint8_t>(c);
}

[[nodiscard]] inline float U8ToFloat(uint8_t v) noexcept { return static_cast<float>(v) * (1.0f / 255.0f); }

[[nodiscard]] inline int32_t MinI32(int32_t a, int32_t b) noexcept { return a < b ? a : b; }
[[nodiscard]] inline int32_t MaxI32(int32_t a, int32_t b) noexcept { return a > b ? a : b; }
[[nodiscard]] inline float MinF(float a, float b) noexcept { return a < b ? a : b; }
[[nodiscard]] inline float MaxF(float a, float b) noexcept { return a > b ? a : b; }
[[nodiscard]] inline float AbsF(float v) noexcept { return v < 0.0f ? -v : v; }

struct Float4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct MeshFrameUbo {
    Float4 viewport{};
    Float4 viewportY{};
    Float4 tintScale{1.0f, 1.0f, 1.0f, 1.0f};
    Float4 softMaskRect{0.0f, 0.0f, 0.0f, 0.0f};
    Float4 softMaskFeather{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(MeshFrameUbo) == 80u);

struct MatFrameUbo {
    Float4 viewport{};
    Float4 viewportY{};
    Float4 flashTint{1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(MatFrameUbo) == 48u);

// ---------------------------------------------------------------------------
// Backend abstraction (implemented by D3D12 & WebGL2 mains)
// ---------------------------------------------------------------------------
struct ParityBackendOps {
    rhi::IDevice* device = nullptr;
    void* userCtx = nullptr;
    bool isWebGL2 = false;
    StringView meshVsSource{};
    StringView meshFsSource{};
    StringView matVsSource{};
    StringView matFsSource{};

    Result<void> (*uploadTextureRGBA8)(void* ctx, rhi::TextureHandle tex, uint32_t w, uint32_t h,
                                       Span<const uint8_t> rgba) noexcept = nullptr;
    Result<void> (*readbackTextureRGBA8)(void* ctx, rhi::TextureHandle tex, uint32_t w, uint32_t h,
                                         Span<uint8_t> outRgba) noexcept = nullptr;
    double (*nowMs)(void* ctx) noexcept = nullptr;
    uint32_t (*checkBackendErrors)(void* ctx) noexcept = nullptr;
};

[[nodiscard]] inline size_t CountDeviceBaseLiveResources(const rhi::DeviceBase& dev) noexcept {
    return dev.LiveBufferCount() + dev.LiveTextureCount() + dev.LiveTextureViewCount() + dev.LiveSamplerCount() +
           dev.LiveShaderCount() + dev.LiveBindGroupLayoutCount() + dev.LiveBindGroupCount() +
           dev.LivePipelineLayoutCount() + dev.LiveRenderPipelineCount() + dev.LiveFenceCount() +
           dev.LiveSwapchainCount();
}

[[nodiscard]] inline size_t CountDeviceBasePendingDeferred(const rhi::DeviceBase& dev) noexcept {
    return dev.PendingDeferredCount();
}

[[nodiscard]] inline double ElapsedMsClamped(double t0, double t1) noexcept {
    return (t1 >= t0) ? (t1 - t0) : 0.0;
}

struct ScopedTextureHandle {
    rhi::IDevice* dev = nullptr;
    rhi::TextureHandle handle{};
    ScopedTextureHandle() noexcept = default;
    explicit ScopedTextureHandle(rhi::IDevice& d) noexcept : dev(&d) {}
    ~ScopedTextureHandle() noexcept { Reset(); }
    ScopedTextureHandle(const ScopedTextureHandle&) = delete;
    ScopedTextureHandle& operator=(const ScopedTextureHandle&) = delete;
    void Reset() noexcept {
        if (dev != nullptr && handle.IsValid()) {
            (void)dev->DestroyTexture(handle);
            handle = {};
        }
    }
};

struct ScopedTextureViewHandle {
    rhi::IDevice* dev = nullptr;
    rhi::TextureViewHandle handle{};
    ScopedTextureViewHandle() noexcept = default;
    explicit ScopedTextureViewHandle(rhi::IDevice& d) noexcept : dev(&d) {}
    ~ScopedTextureViewHandle() noexcept { Reset(); }
    ScopedTextureViewHandle(const ScopedTextureViewHandle&) = delete;
    ScopedTextureViewHandle& operator=(const ScopedTextureViewHandle&) = delete;
    void Reset() noexcept {
        if (dev != nullptr && handle.IsValid()) {
            (void)dev->DestroyTextureView(handle);
            handle = {};
        }
    }
};

struct ScopedBindGroupHandle {
    rhi::IDevice* dev = nullptr;
    rhi::BindGroupHandle handle{};
    ScopedBindGroupHandle() noexcept = default;
    explicit ScopedBindGroupHandle(rhi::IDevice& d) noexcept : dev(&d) {}
    ~ScopedBindGroupHandle() noexcept { Reset(); }
    ScopedBindGroupHandle(const ScopedBindGroupHandle&) = delete;
    ScopedBindGroupHandle& operator=(const ScopedBindGroupHandle&) = delete;
    void Reset() noexcept {
        if (dev != nullptr && handle.IsValid()) {
            (void)dev->DestroyBindGroup(handle);
            handle = {};
        }
    }
};

struct ScopedSceneDrain {
    rhi::IDevice* dev = nullptr;
    explicit ScopedSceneDrain(rhi::IDevice& d) noexcept : dev(&d) {}
    ~ScopedSceneDrain() noexcept {
        if (dev != nullptr) {
            (void)dev->WaitIdle();
            dev->CollectGarbage();
        }
    }
    ScopedSceneDrain(const ScopedSceneDrain&) = delete;
    ScopedSceneDrain& operator=(const ScopedSceneDrain&) = delete;
};

struct ParitySceneCapture {
    char name[64]{};
    char category[24]{};     // "normal", "boundary", "negative", "recovery"
    char refSceneName[64]{}; // golden scene name for negative/recovery comparison
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<uint8_t> gpuRgba;
    Array<uint8_t> refRgba;
    double renderMs = 0.0;
    double readbackMs = 0.0;
    uint64_t gpuHash = 0u;
    uint64_t refHash = 0u;
    bool contractChecksOk = false;
    bool gpuOk = false;
    char details[320]{};

    explicit ParitySceneCapture(AllocatorContext alloc) noexcept : gpuRgba(alloc), refRgba(alloc) {}
    ParitySceneCapture(ParitySceneCapture&&) noexcept = default;
    ParitySceneCapture& operator=(ParitySceneCapture&&) noexcept = default;
};

// ---------------------------------------------------------------------------
// CPU Reference Rasterizer (top-left origin, linear premul RGBA8)
// ---------------------------------------------------------------------------
struct CpuTexture {
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<uint8_t> rgba;

    explicit CpuTexture(AllocatorContext alloc) noexcept : rgba(alloc) {}

    [[nodiscard]] bool Allocate(uint32_t w, uint32_t h, uint8_t fillR = 0u, uint8_t fillG = 0u, uint8_t fillB = 0u,
                                uint8_t fillA = 0u) noexcept {
        if (w == 0u || h == 0u) return false;
        const uint64_t pxCount = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
        if (pxCount > (static_cast<uint64_t>(SIZE_MAX) / 4u)) return false;
        width = w;
        height = h;
        rgba.Clear();
        const size_t total = static_cast<size_t>(pxCount * 4u);
        if (!rgba.Reserve(total)) return false;
        for (size_t i = 0u; i < total; i += 4u) {
            if (!rgba.TryPushBack(fillR) || !rgba.TryPushBack(fillG) || !rgba.TryPushBack(fillB) ||
                !rgba.TryPushBack(fillA)) {
                rgba.Clear();
                width = 0u;
                height = 0u;
                return false;
            }
        }
        return true;
    }

    void SetPixel(uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
        if (x >= width || y >= height) return;
        const size_t idx = (static_cast<size_t>(y) * width + x) * 4u;
        rgba[idx + 0u] = r;
        rgba[idx + 1u] = g;
        rgba[idx + 2u] = b;
        rgba[idx + 3u] = a;
    }

    [[nodiscard]] Float4 SampleNearest(float u, float v) const noexcept {
        if (width == 0u || height == 0u) return Float4{1.0f, 1.0f, 1.0f, 1.0f};
        const float cu = Clamp01(u);
        const float cv = Clamp01(v);
        int32_t ix = static_cast<int32_t>(floorf(cu * static_cast<float>(width)));
        int32_t iy = static_cast<int32_t>(floorf(cv * static_cast<float>(height)));
        if (ix >= static_cast<int32_t>(width)) ix = static_cast<int32_t>(width) - 1;
        if (iy >= static_cast<int32_t>(height)) iy = static_cast<int32_t>(height) - 1;
        if (ix < 0) ix = 0;
        if (iy < 0) iy = 0;
        const size_t idx = (static_cast<size_t>(iy) * width + static_cast<size_t>(ix)) * 4u;
        return Float4{U8ToFloat(rgba[idx + 0u]), U8ToFloat(rgba[idx + 1u]), U8ToFloat(rgba[idx + 2u]),
                      U8ToFloat(rgba[idx + 3u])};
    }
};

struct CpuStencilTarget {
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<uint8_t> stencil;

    explicit CpuStencilTarget(AllocatorContext alloc) noexcept : stencil(alloc) {}

    [[nodiscard]] bool Allocate(uint32_t w, uint32_t h, uint8_t clearVal = 0u) noexcept {
        if (w == 0u || h == 0u) return false;
        const uint64_t n64 = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
        if (n64 > static_cast<uint64_t>(SIZE_MAX)) return false;
        width = w;
        height = h;
        stencil.Clear();
        const size_t n = static_cast<size_t>(n64);
        if (!stencil.Reserve(n)) return false;
        for (size_t i = 0u; i < n; ++i) {
            if (!stencil.TryPushBack(clearVal)) {
                stencil.Clear();
                width = 0u;
                height = 0u;
                return false;
            }
        }
        return true;
    }
};

struct CpuDrawState {
    render::BlendMode2D blendMode = render::BlendMode2D::PremultipliedAlpha;
    uint8_t colorWriteMask = 0x0Fu;
    bool useScissor = false;
    rhi::Rect2D scissor{};
    bool stencilEnabled = false;
    rhi::CompareOp stencilCompare = rhi::CompareOp::Always;
    rhi::StencilOp stencilPassOp = rhi::StencilOp::Keep;
    uint8_t stencilReadMask = 0xFFu;
    uint8_t stencilWriteMask = 0x00u;
    uint8_t stencilRef = 0u;
    Float4 tintScale{1.0f, 1.0f, 1.0f, 1.0f};
    Float4 softMaskRect{0.0f, 0.0f, 0.0f, 0.0f};
    Float4 softMaskFeather{0.0f, 0.0f, 0.0f, 0.0f};
};

[[nodiscard]] inline bool EvalStencilCompare(rhi::CompareOp op, uint8_t refVal, uint8_t bufVal,
                                             uint8_t readMask) noexcept {
    const uint8_t a = static_cast<uint8_t>(refVal & readMask);
    const uint8_t b = static_cast<uint8_t>(bufVal & readMask);
    switch (op) {
        case rhi::CompareOp::Never: return false;
        case rhi::CompareOp::Less: return a < b;
        case rhi::CompareOp::Equal: return a == b;
        case rhi::CompareOp::LessEqual: return a <= b;
        case rhi::CompareOp::Greater: return a > b;
        case rhi::CompareOp::NotEqual: return a != b;
        case rhi::CompareOp::GreaterEqual: return a >= b;
        case rhi::CompareOp::Always: return true;
    }
    return true;
}

inline void ApplyStencilOp(uint8_t& bufVal, rhi::StencilOp op, uint8_t refVal, uint8_t writeMask) noexcept {
    if (writeMask == 0u || op == rhi::StencilOp::Keep) return;
    uint8_t next = bufVal;
    switch (op) {
        case rhi::StencilOp::Zero: next = 0u; break;
        case rhi::StencilOp::Replace: next = refVal; break;
        case rhi::StencilOp::IncrementClamp: next = (bufVal < 255u) ? static_cast<uint8_t>(bufVal + 1u) : 255u; break;
        case rhi::StencilOp::DecrementClamp: next = (bufVal > 0u) ? static_cast<uint8_t>(bufVal - 1u) : 0u; break;
        case rhi::StencilOp::Invert: next = static_cast<uint8_t>(~bufVal); break;
        case rhi::StencilOp::IncrementWrap: next = static_cast<uint8_t>(bufVal + 1u); break;
        case rhi::StencilOp::DecrementWrap: next = static_cast<uint8_t>(bufVal - 1u); break;
        default: break;
    }
    bufVal = static_cast<uint8_t>((bufVal & static_cast<uint8_t>(~writeMask)) | (next & writeMask));
}

inline void BlendPixelCpu(CpuTexture& dst, uint32_t x, uint32_t y, Float4 src, render::BlendMode2D mode) noexcept {
    const size_t idx = (static_cast<size_t>(y) * dst.width + x) * 4u;
    const float dr = U8ToFloat(dst.rgba[idx + 0u]);
    const float dg = U8ToFloat(dst.rgba[idx + 1u]);
    const float db = U8ToFloat(dst.rgba[idx + 2u]);
    const float da = U8ToFloat(dst.rgba[idx + 3u]);

    float outR = src.x;
    float outG = src.y;
    float outB = src.z;
    float outA = src.w;
    if (mode == render::BlendMode2D::PremultipliedAlpha) {
        const float invA = 1.0f - src.w;
        outR = src.x + dr * invA;
        outG = src.y + dg * invA;
        outB = src.z + db * invA;
        outA = src.w + da * invA;
    } else if (mode == render::BlendMode2D::Alpha) {
        const float invA = 1.0f - src.w;
        outR = src.x * src.w + dr * invA;
        outG = src.y * src.w + dg * invA;
        outB = src.z * src.w + db * invA;
        outA = src.w + da * invA;
    }
    dst.rgba[idx + 0u] = FloatToU8(outR);
    dst.rgba[idx + 1u] = FloatToU8(outG);
    dst.rgba[idx + 2u] = FloatToU8(outB);
    dst.rgba[idx + 3u] = FloatToU8(outA);
}

inline void RasterizeMeshCpu(CpuTexture& dst, CpuStencilTarget* stencil, const CpuTexture& tex0,
                             Span<const render::Vertex2D> verts, Span<const uint16_t> indices,
                             const CpuDrawState& state) noexcept {
    const int32_t clipX0 = state.useScissor ? MaxI32(0, state.scissor.x) : 0;
    const int32_t clipY0 = state.useScissor ? MaxI32(0, state.scissor.y) : 0;
    const int32_t clipX1 = state.useScissor
                               ? MinI32(static_cast<int32_t>(dst.width),
                                        state.scissor.x + static_cast<int32_t>(state.scissor.width))
                               : static_cast<int32_t>(dst.width);
    const int32_t clipY1 = state.useScissor
                               ? MinI32(static_cast<int32_t>(dst.height),
                                        state.scissor.y + static_cast<int32_t>(state.scissor.height))
                               : static_cast<int32_t>(dst.height);
    if (clipX0 >= clipX1 || clipY0 >= clipY1) return;

    auto isTopLeftEdge = [](float ax, float ay, float bx, float by) noexcept -> bool {
        const float dy = by - ay;
        const float dx = bx - ax;
        return (dy < 0.0f) || (dy == 0.0f && dx > 0.0f);
    };

    for (size_t i = 0u; i + 2u < indices.Size(); i += 3u) {
        render::Vertex2D v0 = verts[indices[i + 0u]];
        render::Vertex2D v1 = verts[indices[i + 1u]];
        render::Vertex2D v2 = verts[indices[i + 2u]];

        float area = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
        if (AbsF(area) < 1e-6f) continue;
        if (area < 0.0f) {
            render::Vertex2D tmp = v1;
            v1 = v2;
            v2 = tmp;
            area = -area;
        }
        const float invArea = 1.0f / area;

        const int32_t minX = MaxI32(clipX0, static_cast<int32_t>(floorf(MinF(v0.x, MinF(v1.x, v2.x)))));
        const int32_t maxX = MinI32(clipX1 - 1, static_cast<int32_t>(ceilf(MaxF(v0.x, MaxF(v1.x, v2.x)))));
        const int32_t minY = MaxI32(clipY0, static_cast<int32_t>(floorf(MinF(v0.y, MinF(v1.y, v2.y)))));
        const int32_t maxY = MinI32(clipY1 - 1, static_cast<int32_t>(ceilf(MaxF(v0.y, MaxF(v1.y, v2.y)))));

        const bool tl0 = isTopLeftEdge(v1.x, v1.y, v2.x, v2.y);
        const bool tl1 = isTopLeftEdge(v2.x, v2.y, v0.x, v0.y);
        const bool tl2 = isTopLeftEdge(v0.x, v0.y, v1.x, v1.y);

        const Float4 c0{U8ToFloat(render::UnpackColorR(v0.colorRGBA)), U8ToFloat(render::UnpackColorG(v0.colorRGBA)),
                        U8ToFloat(render::UnpackColorB(v0.colorRGBA)), U8ToFloat(render::UnpackColorA(v0.colorRGBA))};
        const Float4 c1{U8ToFloat(render::UnpackColorR(v1.colorRGBA)), U8ToFloat(render::UnpackColorG(v1.colorRGBA)),
                        U8ToFloat(render::UnpackColorB(v1.colorRGBA)), U8ToFloat(render::UnpackColorA(v1.colorRGBA))};
        const Float4 c2{U8ToFloat(render::UnpackColorR(v2.colorRGBA)), U8ToFloat(render::UnpackColorG(v2.colorRGBA)),
                        U8ToFloat(render::UnpackColorB(v2.colorRGBA)), U8ToFloat(render::UnpackColorA(v2.colorRGBA))};

        for (int32_t py = minY; py <= maxY; ++py) {
            const float cy = static_cast<float>(py) + 0.5f;
            for (int32_t px = minX; px <= maxX; ++px) {
                const float cx = static_cast<float>(px) + 0.5f;
                const float w0 = (v2.x - v1.x) * (cy - v1.y) - (v2.y - v1.y) * (cx - v1.x);
                const float w1 = (v0.x - v2.x) * (cy - v2.y) - (v0.y - v2.y) * (cx - v2.x);
                const float w2 = (v1.x - v0.x) * (cy - v0.y) - (v1.y - v0.y) * (cx - v0.x);
                const bool in0 = (w0 > 0.0f) || (w0 == 0.0f && tl0);
                const bool in1 = (w1 > 0.0f) || (w1 == 0.0f && tl1);
                const bool in2 = (w2 > 0.0f) || (w2 == 0.0f && tl2);
                if (!in0 || !in1 || !in2) continue;

                const uint32_t ux = static_cast<uint32_t>(px);
                const uint32_t uy = static_cast<uint32_t>(py);
                if (state.stencilEnabled && stencil != nullptr) {
                    uint8_t& sb = stencil->stencil[static_cast<size_t>(uy) * stencil->width + ux];
                    if (!EvalStencilCompare(state.stencilCompare, state.stencilRef, sb, state.stencilReadMask)) {
                        continue;
                    }
                    ApplyStencilOp(sb, state.stencilPassOp, state.stencilRef, state.stencilWriteMask);
                }
                if (state.colorWriteMask == 0u) continue;

                const float b0 = w0 * invArea;
                const float b1 = w1 * invArea;
                const float b2 = w2 * invArea;
                const float u = b0 * v0.u + b1 * v1.u + b2 * v2.u;
                const float v = b0 * v0.v + b1 * v1.v + b2 * v2.v;
                const Float4 col{b0 * c0.x + b1 * c1.x + b2 * c2.x, b0 * c0.y + b1 * c1.y + b2 * c2.y,
                                 b0 * c0.z + b1 * c1.z + b2 * c2.z, b0 * c0.w + b1 * c1.w + b2 * c2.w};
                const Float4 tex = tex0.SampleNearest(u, v);
                Float4 out{col.x * tex.x * state.tintScale.x, col.y * tex.y * state.tintScale.y,
                           col.z * tex.z * state.tintScale.z, col.w * tex.w * state.tintScale.w};

                if (state.softMaskRect.z > state.softMaskRect.x) {
                    const float x0 = state.softMaskRect.x;
                    const float y0 = state.softMaskRect.y;
                    const float x1 = state.softMaskRect.z;
                    const float y1 = state.softMaskRect.w;
                    float cov = 1.0f;
                    if (cx < x0 || cx >= x1 || cy < y0 || cy >= y1) {
                        cov = 0.0f;
                    } else {
                        if (state.softMaskFeather.x > 0.0f) cov *= Clamp01((cx - x0) / state.softMaskFeather.x);
                        if (state.softMaskFeather.y > 0.0f) cov *= Clamp01((x1 - cx) / state.softMaskFeather.y);
                        if (state.softMaskFeather.z > 0.0f) cov *= Clamp01((cy - y0) / state.softMaskFeather.z);
                        if (state.softMaskFeather.w > 0.0f) cov *= Clamp01((y1 - cy) / state.softMaskFeather.w);
                    }
                    out.x *= cov;
                    out.y *= cov;
                    out.z *= cov;
                    out.w *= cov;
                }
                BlendPixelCpu(dst, ux, uy, out, state.blendMode);
            }
        }
    }
}

inline void RasterizeMaterialQuadsCpu(CpuTexture& dst, const CpuTexture& srcTex, const CpuTexture& maskTex,
                                      Span<const render::Instance2D> instances, Span<const uint32_t> paramWords,
                                      Float4 flashTint) noexcept {
    for (size_t i = 0u; i < instances.Size(); ++i) {
        const render::Instance2D& inst = instances[i];
        const uint32_t word = paramWords[i];
        const float flash = static_cast<float>(word & 0xFFu) * (1.0f / 255.0f);
        const float dissolve = static_cast<float>((word >> 8u) & 0xFFu) * (1.0f / 255.0f);
        const float opacity = static_cast<float>((word >> 16u) & 0xFFu) * (1.0f / 255.0f);
        const uint32_t style = (word >> 24u) & 0xFFu;

        const float x0 = inst.x - inst.sx * 0.5f;
        const float y0 = inst.y - inst.sy * 0.5f;
        const float x1 = inst.x + inst.sx * 0.5f;
        const float y1 = inst.y + inst.sy * 0.5f;

        const Float4 tint{U8ToFloat(render::UnpackColorR(inst.colorRGBA)),
                          U8ToFloat(render::UnpackColorG(inst.colorRGBA)),
                          U8ToFloat(render::UnpackColorB(inst.colorRGBA)),
                          U8ToFloat(render::UnpackColorA(inst.colorRGBA))};

        const int32_t minX = MaxI32(0, static_cast<int32_t>(floorf(x0)));
        const int32_t maxX = MinI32(static_cast<int32_t>(dst.width) - 1, static_cast<int32_t>(ceilf(x1)));
        const int32_t minY = MaxI32(0, static_cast<int32_t>(floorf(y0)));
        const int32_t maxY = MinI32(static_cast<int32_t>(dst.height) - 1, static_cast<int32_t>(ceilf(y1)));

        for (int32_t py = minY; py <= maxY; ++py) {
            const float cy = static_cast<float>(py) + 0.5f;
            if (cy < y0 || cy >= y1) continue;
            const float fy = (cy - y0) / inst.sy;
            const float v = LerpF(inst.v0, inst.v1, fy);
            for (int32_t px = minX; px <= maxX; ++px) {
                const float cx = static_cast<float>(px) + 0.5f;
                if (cx < x0 || cx >= x1) continue;
                const float fx = (cx - x0) / inst.sx;
                const float u = LerpF(inst.u0, inst.u1, fx);

                const Float4 src = srcTex.SampleNearest(u, v);
                const float maskVal = maskTex.SampleNearest(u, v).x;

                float r = src.x * tint.x;
                float g = src.y * tint.y;
                float b = src.z * tint.z;
                if (style == 1u) {
                    const float luma = r * 0.2126f + g * 0.7152f + b * 0.0722f;
                    r = luma;
                    g = luma;
                    b = luma;
                }
                const float ft = flash * flashTint.w;
                r = LerpF(r, flashTint.x, ft);
                g = LerpF(g, flashTint.y, ft);
                b = LerpF(b, flashTint.z, ft);

                float dissolveCov = 1.0f;
                if (dissolve >= 1.0f) {
                    dissolveCov = 0.0f;
                } else if (dissolve > 0.0f) {
                    dissolveCov = SmoothStepF(dissolve - 0.05f, dissolve + 0.05f, maskVal);
                }
                const float alpha = src.w * tint.w * opacity * dissolveCov;
                const Float4 premul{r * alpha, g * alpha, b * alpha, alpha};
                BlendPixelCpu(dst, static_cast<uint32_t>(px), static_cast<uint32_t>(py), premul,
                              render::BlendMode2D::PremultipliedAlpha);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Quad mesh helper (20B Vertex2D)
// ---------------------------------------------------------------------------
template <typename T>
inline bool PushGrow(Array<T>& arr, const T& val) noexcept {
    if (arr.Size() >= arr.Capacity()) {
        const size_t nextCap = arr.Capacity() == 0u ? 64u : arr.Capacity() * 2u;
        if (!arr.Reserve(nextCap)) return false;
    }
    return arr.TryPushBack(val);
}

[[nodiscard]] inline bool AppendRectQuad(Array<render::Vertex2D>& verts, Array<uint16_t>& indices, float x0, float y0,
                                         float x1, float y1, uint32_t colorRGBA, float u0 = 0.0f, float v0 = 0.0f,
                                         float u1 = 1.0f, float v1 = 1.0f) noexcept {
    if (verts.Size() + 4u > 65535u) return false;
    const uint16_t base = static_cast<uint16_t>(verts.Size());
    return PushGrow(verts, render::Vertex2D{x0, y0, colorRGBA, u0, v0}) &&
           PushGrow(verts, render::Vertex2D{x1, y0, colorRGBA, u1, v0}) &&
           PushGrow(verts, render::Vertex2D{x1, y1, colorRGBA, u1, v1}) &&
           PushGrow(verts, render::Vertex2D{x0, y1, colorRGBA, u0, v1}) &&
           PushGrow(indices, base) &&
           PushGrow(indices, static_cast<uint16_t>(base + 1u)) &&
           PushGrow(indices, static_cast<uint16_t>(base + 2u)) &&
           PushGrow(indices, base) &&
           PushGrow(indices, static_cast<uint16_t>(base + 2u)) &&
           PushGrow(indices, static_cast<uint16_t>(base + 3u));
}

// ---------------------------------------------------------------------------
// GPU Shared Pipeline & Resource Context (created fresh per device epoch!)
// ---------------------------------------------------------------------------
class ParityGpuContext {
public:
    ParityGpuContext(AllocatorContext alloc, const ParityBackendOps& ops) noexcept : m_alloc(alloc), m_ops(ops) {}

    ~ParityGpuContext() noexcept { Destroy(); }

    ParityGpuContext(const ParityGpuContext&) = delete;
    ParityGpuContext& operator=(const ParityGpuContext&) = delete;

    [[nodiscard]] bool Initialize() noexcept {
        if (m_ops.device == nullptr || m_ops.uploadTextureRGBA8 == nullptr || m_ops.readbackTextureRGBA8 == nullptr ||
            m_ops.nowMs == nullptr) {
            return false;
        }
        Destroy();
        if (!InitializeInternal()) {
            Destroy();
            return false;
        }
        m_initialized = true;
        return true;
    }

    void Destroy() noexcept {
        if (m_ops.device == nullptr) return;
        rhi::IDevice& dev = *m_ops.device;
        (void)dev.WaitIdle();
        auto dropBg = [&](rhi::BindGroupHandle& h) {
            if (h.IsValid()) { (void)dev.DestroyBindGroup(h); h = {}; }
        };
        auto dropBuf = [&](rhi::BufferHandle& h) {
            if (h.IsValid()) { (void)dev.DestroyBuffer(h); h = {}; }
        };
        auto dropPipe = [&](rhi::RenderPipelineHandle& h) {
            if (h.IsValid()) { (void)dev.DestroyRenderPipeline(h); h = {}; }
        };
        dropBg(m_whiteBg);
        for (uint32_t i = 0u; i < kMaxUboSlots; ++i) {
            dropBg(m_uboBgs[i]);
            dropBuf(m_ubos[i]);
        }
        dropBuf(m_vb);
        dropBuf(m_ib);
        dropBuf(m_instBuf);
        dropBuf(m_paramBuf);
        dropPipe(m_pipeMeshOpaque);
        dropPipe(m_pipeMeshPremul);
        dropPipe(m_pipeMeshOpaqueDS);
        dropPipe(m_pipeMeshPremulDS);
        dropPipe(m_pipeStencilWriteParent);
        dropPipe(m_pipeStencilClearChild);
        dropPipe(m_pipeStencilWriteChild);
        dropPipe(m_pipeStencilTestInside);
        dropPipe(m_pipeStencilTestOutside);
        dropPipe(m_pipeStencilTestIgnore);
        dropPipe(m_pipeMatPremul);
        if (m_whiteView.IsValid()) { (void)dev.DestroyTextureView(m_whiteView); m_whiteView = {}; }
        if (m_whiteTex.IsValid()) { (void)dev.DestroyTexture(m_whiteTex); m_whiteTex = {}; }
        if (m_nearestSampler.IsValid()) { (void)dev.DestroySampler(m_nearestSampler); m_nearestSampler = {}; }
        if (m_meshPl.IsValid()) { (void)dev.DestroyPipelineLayout(m_meshPl); m_meshPl = {}; }
        if (m_matPl.IsValid()) { (void)dev.DestroyPipelineLayout(m_matPl); m_matPl = {}; }
        if (m_meshBgl0.IsValid()) { (void)dev.DestroyBindGroupLayout(m_meshBgl0); m_meshBgl0 = {}; }
        if (m_matBgl0.IsValid()) { (void)dev.DestroyBindGroupLayout(m_matBgl0); m_matBgl0 = {}; }
        if (m_frameBgl1.IsValid()) { (void)dev.DestroyBindGroupLayout(m_frameBgl1); m_frameBgl1 = {}; }
        if (m_meshVs.IsValid()) { (void)dev.DestroyShaderModule(m_meshVs); m_meshVs = {}; }
        if (m_meshFs.IsValid()) { (void)dev.DestroyShaderModule(m_meshFs); m_meshFs = {}; }
        if (m_matVs.IsValid()) { (void)dev.DestroyShaderModule(m_matVs); m_matVs = {}; }
        if (m_matFs.IsValid()) { (void)dev.DestroyShaderModule(m_matFs); m_matFs = {}; }
        (void)dev.WaitIdle();
        dev.CollectGarbage();
        m_initialized = false;
    }

private:
    [[nodiscard]] bool InitializeInternal() noexcept {
        rhi::IDevice& dev = *m_ops.device;

        auto makeShader = [&](rhi::ShaderStage stage, const char* entry, StringView src,
                              rhi::ShaderModuleHandle& out) -> bool {
            rhi::ShaderModuleDesc d{};
            d.stage = stage;
            d.entryPoint = StringView(entry);
            d.source = src;
            auto r = dev.CreateShaderModule(d);
            if (r.IsErr()) {
                printf("FAIL CreateShaderModule(%s): %.*s\n", entry, static_cast<int>(r.GetError().message.Size()),
                       r.GetError().message.Data());
                return false;
            }
            out = r.Value();
            return true;
        };

        if (!makeShader(rhi::ShaderStage::Vertex, "meshVs", m_ops.meshVsSource, m_meshVs) ||
            !makeShader(rhi::ShaderStage::Fragment, "meshFs", m_ops.meshFsSource, m_meshFs) ||
            !makeShader(rhi::ShaderStage::Vertex, "matVs", m_ops.matVsSource, m_matVs) ||
            !makeShader(rhi::ShaderStage::Fragment, "matFs", m_ops.matFsSource, m_matFs)) {
            return false;
        }

        // Group 0 for Mesh: tex0 (b=0), samp0 (b=1)
        const rhi::BindingLayoutEntry meshG0[2] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        auto mBgl0 = dev.CreateBindGroupLayout({"parity_mesh_g0", 0u, Span<const rhi::BindingLayoutEntry>(meshG0, 2u)});
        // Group 1 for Mesh/Mat: frameParams UBO (b=0) visible to VS | FS
        const rhi::BindingLayoutEntry frameG1[1] = {
            {0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 1u},
        };
        auto frameBgl1 =
            dev.CreateBindGroupLayout({"parity_frame_g1", 1u, Span<const rhi::BindingLayoutEntry>(frameG1, 1u)});
        // Group 0 for Mat: tex0 (b=0), tex1 (b=1), samp0 (b=2), samp1 (b=3)
        const rhi::BindingLayoutEntry matG0[4] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {2u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {3u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        auto matBgl0 = dev.CreateBindGroupLayout({"parity_mat_g0", 0u, Span<const rhi::BindingLayoutEntry>(matG0, 4u)});
        if (mBgl0.IsErr() || frameBgl1.IsErr() || matBgl0.IsErr()) return false;
        m_meshBgl0 = mBgl0.Value();
        m_frameBgl1 = frameBgl1.Value();
        m_matBgl0 = matBgl0.Value();

        const rhi::BindGroupLayoutHandle meshBgls[2] = {m_meshBgl0, m_frameBgl1};
        auto meshPl = dev.CreatePipelineLayout({"parity_mesh_pl", Span<const rhi::BindGroupLayoutHandle>(meshBgls, 2u)});
        const rhi::BindGroupLayoutHandle matBgls[2] = {m_matBgl0, m_frameBgl1};
        auto matPl = dev.CreatePipelineLayout({"parity_mat_pl", Span<const rhi::BindGroupLayoutHandle>(matBgls, 2u)});
        if (meshPl.IsErr() || matPl.IsErr()) return false;
        m_meshPl = meshPl.Value();
        m_matPl = matPl.Value();

        // Nearest sampler
        auto sampRes = dev.CreateSampler(render::MakeSamplerDesc2D(render::FilterMode2D::Nearest));
        if (sampRes.IsErr()) return false;
        m_nearestSampler = sampRes.Value();

        // 1x1 white texture
        rhi::TextureDesc whiteDesc{};
        whiteDesc.label = StringView("parity_white1x1");
        whiteDesc.format = rhi::Format::RGBA8Unorm;
        whiteDesc.extent = {1u, 1u, 1u};
        whiteDesc.mipLevels = 1u;
        whiteDesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        auto wTexRes = dev.CreateTexture(whiteDesc);
        if (wTexRes.IsErr()) return false;
        m_whiteTex = wTexRes.Value();
        auto wViewRes = dev.CreateTextureView(m_whiteTex, {});
        if (wViewRes.IsErr()) return false;
        m_whiteView = wViewRes.Value();
        const uint8_t whitePx[4] = {255u, 255u, 255u, 255u};
        if (m_ops.uploadTextureRGBA8(m_ops.userCtx, m_whiteTex, 1u, 1u, Span<const uint8_t>(whitePx, 4u)).IsErr()) {
            return false;
        }

        // Pipelines:
        // 1) Mesh Opaque (no depth/stencil)
        // 2) Mesh Premul (no depth/stencil)
        // 3) Mesh Opaque with D24S8 (stencil disabled, for clearing background inside stencil render pass)
        // 4) Mesh Premul with D24S8 (stencil disabled, for broken-mask negative test + soft-edge panel)
        // 5) Material Premul (48B+4B dual stream, no depth/stencil)
        rhi::DepthStencilState dsNoTest{};
        dsNoTest.format = rhi::Format::D24UnormS8Uint;
        dsNoTest.depthWriteEnabled = false;
        dsNoTest.depthCompare = rhi::CompareOp::Always;
        dsNoTest.stencilEnabled = false;

        if (!CreateMeshPipeline("mesh_opaque", render::BlendMode2D::Opaque, rhi::Format::Undefined, {}, 0x0Fu,
                                m_pipeMeshOpaque) ||
            !CreateMeshPipeline("mesh_premul", render::BlendMode2D::PremultipliedAlpha, rhi::Format::Undefined, {},
                                0x0Fu, m_pipeMeshPremul) ||
            !CreateMeshPipeline("mesh_opaque_ds", render::BlendMode2D::Opaque, rhi::Format::D24UnormS8Uint, dsNoTest,
                                0x0Fu, m_pipeMeshOpaqueDS) ||
            !CreateMeshPipeline("mesh_premul_ds", render::BlendMode2D::PremultipliedAlpha, rhi::Format::D24UnormS8Uint,
                                dsNoTest, 0x0Fu, m_pipeMeshPremulDS)) {
            return false;
        }

        // Stencil pipelines derived directly from engine MakeStencilPipelineSpec2D!
        // Parent bit P=0x01 (write parent bit with parentRead=0, parentRef=0, localBit=0x01)
        const auto specWriteParent = render::MakeStencilPipelineSpec2D(render::StencilOpRole2D::WriteUnionMember, 0u, 0u, 0x01u);
        const auto specClearChild = render::MakeStencilPipelineSpec2D(render::StencilOpRole2D::ClearBit, 0x01u, 0x01u, 0x02u);
        const auto specWriteChild = render::MakeStencilPipelineSpec2D(render::StencilOpRole2D::WriteUnionMember, 0x01u, 0x01u, 0x02u);
        const auto specTestInside = render::MakeStencilPipelineSpec2D(render::StencilOpRole2D::TestVisibleInside, 0x01u, 0x01u, 0x02u);
        const auto specTestOutside = render::MakeStencilPipelineSpec2D(render::StencilOpRole2D::TestVisibleOutside, 0x01u, 0x01u, 0x02u);
        const auto specTestIgnore = render::MakeStencilPipelineSpec2D(render::StencilOpRole2D::TestIgnoreLocal, 0x01u, 0x01u, 0x02u);
        if (specWriteParent.IsErr() || specClearChild.IsErr() || specWriteChild.IsErr() || specTestInside.IsErr() ||
            specTestOutside.IsErr() || specTestIgnore.IsErr()) {
            return false;
        }

        if (!CreateMeshPipeline("stencil_write_p", render::BlendMode2D::Opaque, rhi::Format::D24UnormS8Uint,
                                specWriteParent.Value().depthStencil, specWriteParent.Value().colorWriteMask,
                                m_pipeStencilWriteParent) ||
            !CreateMeshPipeline("stencil_clear_c", render::BlendMode2D::Opaque, rhi::Format::D24UnormS8Uint,
                                specClearChild.Value().depthStencil, specClearChild.Value().colorWriteMask,
                                m_pipeStencilClearChild) ||
            !CreateMeshPipeline("stencil_write_c", render::BlendMode2D::Opaque, rhi::Format::D24UnormS8Uint,
                                specWriteChild.Value().depthStencil, specWriteChild.Value().colorWriteMask,
                                m_pipeStencilWriteChild) ||
            !CreateMeshPipeline("stencil_test_in", render::BlendMode2D::PremultipliedAlpha, rhi::Format::D24UnormS8Uint,
                                specTestInside.Value().depthStencil, specTestInside.Value().colorWriteMask,
                                m_pipeStencilTestInside) ||
            !CreateMeshPipeline("stencil_test_out", render::BlendMode2D::PremultipliedAlpha, rhi::Format::D24UnormS8Uint,
                                specTestOutside.Value().depthStencil, specTestOutside.Value().colorWriteMask,
                                m_pipeStencilTestOutside) ||
            !CreateMeshPipeline("stencil_test_ign", render::BlendMode2D::PremultipliedAlpha, rhi::Format::D24UnormS8Uint,
                                specTestIgnore.Value().depthStencil, specTestIgnore.Value().colorWriteMask,
                                m_pipeStencilTestIgnore)) {
            return false;
        }

        // Material dual-stream pipeline (48B Instance2D + 4B inline param)
        const auto matVLayout = render::MakeInstance2DWithParamVertexLayout(0u, 1u);
        const rhi::ColorTargetState matColor = render::MakeColorTargetState2D(render::BlendMode2D::PremultipliedAlpha);
        rhi::RenderPipelineDesc matPd{};
        matPd.label = StringView("parity_mat_premul");
        matPd.layout = m_matPl;
        matPd.vertexShader = m_matVs;
        matPd.fragmentShader = m_matFs;
        matPd.vertexLayout = matVLayout.Desc();
        matPd.primitive.cullMode = rhi::CullMode::None;
        matPd.colorTargets = Span<const rhi::ColorTargetState>(&matColor, 1u);
        auto matPsoRes = dev.CreateRenderPipeline(matPd);
        if (matPsoRes.IsErr()) {
            printf("FAIL CreateRenderPipeline(mat): %.*s\n", static_cast<int>(matPsoRes.GetError().message.Size()),
                   matPsoRes.GetError().message.Data());
            return false;
        }
        m_pipeMatPremul = matPsoRes.Value();

        // Reusable UBOs (64 x 256B = 16 KB so multiple draws in one frame can use distinct 256B UBO slices if needed,
        // or distinct small UBO buffers!)
        // Reusable vertex/index buffers
        if (!MakeBuf("parity_vb", 65536u, rhi::BufferUsage::Vertex, m_vb) ||
            !MakeBuf("parity_ib", 65536u, rhi::BufferUsage::Index, m_ib) ||
            !MakeBuf("parity_inst", 65536u, rhi::BufferUsage::Vertex, m_instBuf) ||
            !MakeBuf("parity_param", 16384u, rhi::BufferUsage::Vertex, m_paramBuf)) {
            return false;
        }
        for (uint32_t i = 0u; i < kMaxUboSlots; ++i) {
            if (!MakeBuf("parity_ubo", 256u, rhi::BufferUsage::Uniform, m_ubos[i])) return false;
            const rhi::BindGroupEntry bgEntry{0u, rhi::BindGroupResource::FromBuffer(m_ubos[i], 0u, 256u)};
            auto bgRes = dev.CreateBindGroup({"parity_ubo_bg", m_frameBgl1, Span<const rhi::BindGroupEntry>(&bgEntry, 1u)});
            if (bgRes.IsErr()) return false;
            m_uboBgs[i] = bgRes.Value();
        }
        const rhi::BindGroupEntry whiteEntries[2] = {
            {0u, rhi::BindGroupResource::FromTextureView(m_whiteView)},
            {1u, rhi::BindGroupResource::FromSampler(m_nearestSampler)},
        };
        auto wBgRes = dev.CreateBindGroup({"parity_white_bg", m_meshBgl0, Span<const rhi::BindGroupEntry>(whiteEntries, 2u)});
        if (wBgRes.IsErr()) return false;
        m_whiteBg = wBgRes.Value();
        return true;
    }

public:

    [[nodiscard]] MeshFrameUbo MakeMeshUbo(uint32_t w, uint32_t h, bool flipV = false) const noexcept {
        MeshFrameUbo u{};
        u.viewport = Float4{2.0f / static_cast<float>(w), 0.0f, -1.0f, flipV ? 1.0f : 0.0f};
        u.viewportY = Float4{0.0f, -2.0f / static_cast<float>(h), 1.0f, 0.0f};
        u.tintScale = Float4{1.0f, 1.0f, 1.0f, 1.0f};
        return u;
    }

    [[nodiscard]] bool WriteMeshUbo(uint32_t slot, const MeshFrameUbo& ubo) noexcept {
        if (slot >= kMaxUboSlots) return false;
        return m_ops.device->WriteBuffer(
                   m_ubos[slot], 0u, Span<const uint8_t>(reinterpret_cast<const uint8_t*>(&ubo), sizeof(ubo)))
            .IsOk();
    }

    [[nodiscard]] bool WriteMatUbo(uint32_t slot, const MatFrameUbo& ubo) noexcept {
        if (slot >= kMaxUboSlots) return false;
        return m_ops.device->WriteBuffer(
                   m_ubos[slot], 0u, Span<const uint8_t>(reinterpret_cast<const uint8_t*>(&ubo), sizeof(ubo)))
            .IsOk();
    }

    [[nodiscard]] bool CreateColorRT(uint32_t w, uint32_t h, rhi::TextureHandle& outTex,
                                     rhi::TextureViewHandle& outView) noexcept {
        rhi::TextureDesc td{};
        td.label = StringView("parity_rt");
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = {w, h, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
        auto tRes = m_ops.device->CreateTexture(td);
        if (tRes.IsErr()) return false;
        auto vRes = m_ops.device->CreateTextureView(tRes.Value(), {});
        if (vRes.IsErr()) {
            (void)m_ops.device->DestroyTexture(tRes.Value());
            return false;
        }
        outTex = tRes.Value();
        outView = vRes.Value();
        return true;
    }

    [[nodiscard]] bool CreateDepthStencilRT(uint32_t w, uint32_t h, rhi::TextureHandle& outTex,
                                            rhi::TextureViewHandle& outView) noexcept {
        rhi::TextureDesc td{};
        td.label = StringView("parity_d24s8");
        td.format = rhi::Format::D24UnormS8Uint;
        td.extent = {w, h, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::DepthStencilAttachment;
        auto tRes = m_ops.device->CreateTexture(td);
        if (tRes.IsErr()) return false;
        rhi::TextureViewDesc vd{};
        vd.label = StringView("parity_d24s8_view");
        vd.range.aspect = rhi::TextureAspect::All;
        auto vRes = m_ops.device->CreateTextureView(tRes.Value(), vd);
        if (vRes.IsErr()) {
            (void)m_ops.device->DestroyTexture(tRes.Value());
            return false;
        }
        outTex = tRes.Value();
        outView = vRes.Value();
        return true;
    }

    [[nodiscard]] bool CreateSampledTex(const CpuTexture& cpu, rhi::TextureHandle& outTex,
                                        rhi::TextureViewHandle& outView) noexcept {
        rhi::TextureDesc td{};
        td.label = StringView("parity_sampled");
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = {cpu.width, cpu.height, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        auto tRes = m_ops.device->CreateTexture(td);
        if (tRes.IsErr()) return false;
        auto vRes = m_ops.device->CreateTextureView(tRes.Value(), {});
        if (vRes.IsErr()) {
            (void)m_ops.device->DestroyTexture(tRes.Value());
            return false;
        }
        if (m_ops.uploadTextureRGBA8(m_ops.userCtx, tRes.Value(), cpu.width, cpu.height, cpu.rgba.AsSpan()).IsErr()) {
            (void)m_ops.device->DestroyTextureView(vRes.Value());
            (void)m_ops.device->DestroyTexture(tRes.Value());
            return false;
        }
        outTex = tRes.Value();
        outView = vRes.Value();
        return true;
    }

    [[nodiscard]] rhi::BindGroupHandle CreateMeshTexBindGroup(rhi::TextureViewHandle view) noexcept {
        const rhi::BindGroupEntry entries[2] = {
            {0u, rhi::BindGroupResource::FromTextureView(view)},
            {1u, rhi::BindGroupResource::FromSampler(m_nearestSampler)},
        };
        auto r = m_ops.device->CreateBindGroup({"parity_mtex_bg", m_meshBgl0, Span<const rhi::BindGroupEntry>(entries, 2u)});
        return r.IsOk() ? r.Value() : rhi::BindGroupHandle{};
    }

    [[nodiscard]] rhi::BindGroupHandle CreateMatTexBindGroup(rhi::TextureViewHandle srcView,
                                                             rhi::TextureViewHandle maskView) noexcept {
        const rhi::BindGroupEntry entries[4] = {
            {0u, rhi::BindGroupResource::FromTextureView(srcView)},
            {1u, rhi::BindGroupResource::FromTextureView(maskView)},
            {2u, rhi::BindGroupResource::FromSampler(m_nearestSampler)},
            {3u, rhi::BindGroupResource::FromSampler(m_nearestSampler)},
        };
        auto r = m_ops.device->CreateBindGroup({"parity_mat_bg", m_matBgl0, Span<const rhi::BindGroupEntry>(entries, 4u)});
        return r.IsOk() ? r.Value() : rhi::BindGroupHandle{};
    }

    static constexpr uint32_t kMaxUboSlots = 8u;

    AllocatorContext m_alloc;
    ParityBackendOps m_ops;
    bool m_initialized = false;

    rhi::ShaderModuleHandle m_meshVs{};
    rhi::ShaderModuleHandle m_meshFs{};
    rhi::ShaderModuleHandle m_matVs{};
    rhi::ShaderModuleHandle m_matFs{};
    rhi::BindGroupLayoutHandle m_meshBgl0{};
    rhi::BindGroupLayoutHandle m_matBgl0{};
    rhi::BindGroupLayoutHandle m_frameBgl1{};
    rhi::PipelineLayoutHandle m_meshPl{};
    rhi::PipelineLayoutHandle m_matPl{};
    rhi::SamplerHandle m_nearestSampler{};
    rhi::TextureHandle m_whiteTex{};
    rhi::TextureViewHandle m_whiteView{};
    rhi::BindGroupHandle m_whiteBg{};

    rhi::RenderPipelineHandle m_pipeMeshOpaque{};
    rhi::RenderPipelineHandle m_pipeMeshPremul{};
    rhi::RenderPipelineHandle m_pipeMeshOpaqueDS{};
    rhi::RenderPipelineHandle m_pipeMeshPremulDS{};
    rhi::RenderPipelineHandle m_pipeStencilWriteParent{};
    rhi::RenderPipelineHandle m_pipeStencilClearChild{};
    rhi::RenderPipelineHandle m_pipeStencilWriteChild{};
    rhi::RenderPipelineHandle m_pipeStencilTestInside{};
    rhi::RenderPipelineHandle m_pipeStencilTestOutside{};
    rhi::RenderPipelineHandle m_pipeStencilTestIgnore{};
    rhi::RenderPipelineHandle m_pipeMatPremul{};

    rhi::BufferHandle m_vb{};
    rhi::BufferHandle m_ib{};
    rhi::BufferHandle m_instBuf{};
    rhi::BufferHandle m_paramBuf{};
    rhi::BufferHandle m_ubos[kMaxUboSlots]{};
    rhi::BindGroupHandle m_uboBgs[kMaxUboSlots]{};

private:
    [[nodiscard]] bool MakeBuf(const char* label, uint64_t size, rhi::BufferUsage usage,
                               rhi::BufferHandle& out) noexcept {
        rhi::BufferDesc bd{};
        bd.label = StringView(label);
        bd.size = size;
        bd.usage = usage | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        auto r = m_ops.device->CreateBuffer(bd);
        if (r.IsErr()) return false;
        out = r.Value();
        return true;
    }

    [[nodiscard]] bool CreateMeshPipeline(const char* label, render::BlendMode2D blend, rhi::Format depthFmt,
                                          const rhi::DepthStencilState& ds, uint8_t colorWriteMask,
                                          rhi::RenderPipelineHandle& out) noexcept {
        const auto vLayout = render::MakeVertex2DVertexLayout(0u);
        const rhi::ColorTargetState colorTarget =
            render::MakeColorTargetState2D(blend, rhi::Format::RGBA8Unorm, colorWriteMask);
        rhi::RenderPipelineDesc pd{};
        pd.label = StringView(label);
        pd.layout = m_meshPl;
        pd.vertexShader = m_meshVs;
        pd.fragmentShader = m_meshFs;
        pd.vertexLayout = vLayout.Desc();
        pd.primitive.cullMode = rhi::CullMode::None;
        pd.depthStencil = ds;
        pd.depthStencil.format = depthFmt;
        pd.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1u);
        auto r = m_ops.device->CreateRenderPipeline(pd);
        if (r.IsErr()) {
            printf("FAIL CreateRenderPipeline(%s): %.*s\n", label, static_cast<int>(r.GetError().message.Size()),
                   r.GetError().message.Data());
            return false;
        }
        out = r.Value();
        return true;
    }
};

// ---------------------------------------------------------------------------
// Common helper: allocate output capture + read back RT + compute hashes
// ---------------------------------------------------------------------------
inline bool FinalizeCapture(ParityGpuContext& gpu, ParitySceneCapture& cap, const char* name, const char* category,
                            const char* refSceneName, uint32_t w, uint32_t h, rhi::TextureHandle rtTex,
                            const CpuTexture& cpuRef, double renderMs, bool contractOk, const char* details) noexcept {
    if (w == 0u || h == 0u) return false;
    const uint64_t pxCount = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    if (pxCount > (static_cast<uint64_t>(SIZE_MAX) / 4u)) return false;
    const size_t totalBytes = static_cast<size_t>(pxCount * 4u);
    if (cpuRef.rgba.Size() != totalBytes) return false;

    snprintf(cap.name, sizeof(cap.name), "%s", name);
    snprintf(cap.category, sizeof(cap.category), "%s", category);
    snprintf(cap.refSceneName, sizeof(cap.refSceneName), "%s", refSceneName);
    snprintf(cap.details, sizeof(cap.details), "%s", details);
    cap.width = w;
    cap.height = h;
    cap.renderMs = (renderMs >= 0.0) ? renderMs : 0.0;
    cap.contractChecksOk = contractOk;

    cap.gpuRgba.Clear();
    cap.refRgba.Clear();
    if (!cap.gpuRgba.Reserve(totalBytes) || !cap.refRgba.Reserve(totalBytes)) return false;
    for (size_t i = 0u; i < totalBytes; ++i) {
        if (!cap.gpuRgba.TryPushBack(0u) || !cap.refRgba.TryPushBack(cpuRef.rgba[i])) return false;
    }

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    const Result<void> rbRes = gpu.m_ops.readbackTextureRGBA8(gpu.m_ops.userCtx, rtTex, w, h, cap.gpuRgba.AsSpan());
    const double t1 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    cap.readbackMs = ElapsedMsClamped(t0, t1);
    uint32_t backendErr = 0u;
    if (gpu.m_ops.checkBackendErrors != nullptr) {
        backendErr = gpu.m_ops.checkBackendErrors(gpu.m_ops.userCtx);
    }
    cap.gpuOk = rbRes.IsOk() && (backendErr == 0u);
    if (!rbRes.IsOk()) {
        printf("FAIL readback(%s): %.*s\n", name, static_cast<int>(rbRes.GetError().message.Size()),
               rbRes.GetError().message.Data());
        return false;
    }
    if (backendErr != 0u) {
        printf("FAIL backend error after scene(%s): err=%u\n", name, backendErr);
        return false;
    }
    cap.gpuHash = Hash64(cap.gpuRgba.Data(), totalBytes, 0u);
    cap.refHash = Hash64(cap.refRgba.Data(), totalBytes, 0u);
    return true;
}

// ===========================================================================
// Scene 1: V02 Dual Custom Materials (100 instances, 2 mask textures, 1/3/1 batch check)
// ===========================================================================
inline bool RunSceneV02(ParityGpuContext& gpu, AllocatorContext alloc, ParitySceneCapture& outCap) noexcept {
    constexpr uint32_t kW = 256u;
    constexpr uint32_t kH = 128u;
    rhi::IDevice& dev = *gpu.m_ops.device;

    // Build source texture (20x10 colorful 4-quadrant crisp block) and two distinct mask textures (A: horizontal ramp, B: vertical ramp).
    // Matching 20x10 texels to the 20x10 quad size puts every pixel center dead-center on a texel (zero boundary tie-break ambiguity!).
    CpuTexture srcCpu(alloc);
    CpuTexture maskACpu(alloc);
    CpuTexture maskBCpu(alloc);
    if (!srcCpu.Allocate(20u, 10u) || !maskACpu.Allocate(20u, 10u) || !maskBCpu.Allocate(20u, 10u)) return false;
    for (uint32_t y = 0u; y < 10u; ++y) {
        for (uint32_t x = 0u; x < 20u; ++x) {
            uint8_t r = 220u, g = 60u, b = 60u;
            if (x >= 10u && y < 5u) { r = 60u; g = 210u; b = 80u; }
            else if (x < 10u && y >= 5u) { r = 60u; g = 100u; b = 230u; }
            else if (x >= 10u && y >= 5u) { r = 230u; g = 200u; b = 50u; }
            srcCpu.SetPixel(x, y, r, g, b, 255u);
            const uint8_t rampX = static_cast<uint8_t>((x * 255u) / 19u);
            const uint8_t rampY = static_cast<uint8_t>((y * 255u) / 9u);
            maskACpu.SetPixel(x, y, rampX, rampX, rampX, 255u);
            maskBCpu.SetPixel(x, y, static_cast<uint8_t>(255u - rampY), static_cast<uint8_t>(255u - rampY),
                              static_cast<uint8_t>(255u - rampY), 255u);
        }
    }

    ScopedSceneDrain drain(dev);
    ScopedTextureHandle srcTex(dev), maskATex(dev), maskBTex(dev), rtTex(dev);
    ScopedTextureViewHandle srcView(dev), maskAView(dev), maskBView(dev), rtView(dev);
    ScopedBindGroupHandle bgMatA(dev), bgMatB(dev);
    if (!gpu.CreateSampledTex(srcCpu, srcTex.handle, srcView.handle) ||
        !gpu.CreateSampledTex(maskACpu, maskATex.handle, maskAView.handle) ||
        !gpu.CreateSampledTex(maskBCpu, maskBTex.handle, maskBView.handle) ||
        !gpu.CreateColorRT(kW, kH, rtTex.handle, rtView.handle)) {
        printf("FAIL V02 CreateSampledTex/RT\n");
        return false;
    }
    bgMatA.handle = gpu.CreateMatTexBindGroup(srcView.handle, maskAView.handle);
    bgMatB.handle = gpu.CreateMatTexBindGroup(srcView.handle, maskBView.handle);
    if (!bgMatA.handle.IsValid() || !bgMatB.handle.IsValid()) {
        printf("FAIL V02 CreateMatTexBindGroup\n");
        return false;
    }

    // Exercise REAL engine MaterialSlotTable2D + Graphics2D + Batcher2D + MaterialParamPagePool2D
    // to verify V02 1->3->1 batch counts AND OOB param-page zero-upload rollback!
    bool batchContractOk = false;
    bool oobZeroUploadOk = false;
    uint32_t b1 = 0u, b2 = 0u, b3 = 0u;
    {
        render::MaterialSlotTable2D matTable;
        render::Graphics2D g;
        render::Batcher2D batcher;
        if (matTable.Initialize(alloc, 16u).IsOk() && g.Initialize(alloc, 128u, 64u, 64u).IsOk() &&
            batcher.Initialize(alloc, 128u, 64u, 64u).IsOk()) {
            render::CustomMaterialDesc2D mA{};
            mA.deviceEpoch = dev.GetEpoch();
            mA.pipeline = gpu.m_pipeMatPremul;
            mA.fixedTextureCount = 1u;
            mA.fixedTextures[0].texture = maskATex.handle;
            mA.fixedTextures[0].sampler = gpu.m_nearestSampler;
            mA.blendMode = render::BlendMode2D::PremultipliedAlpha;
            render::CustomMaterialDesc2D mB = mA;
            mB.fixedTextures[0].texture = maskBTex.handle;
            mB.fixedTextures[0].sampler = gpu.m_nearestSampler;
            const auto idA = matTable.RegisterOrFind(mA);
            const auto idB = matTable.RegisterOrFind(mB);
            g.SetDefaultPipelines(gpu.m_pipeMatPremul, gpu.m_pipeMeshPremul);
            g.SetDefaultSampler(gpu.m_nearestSampler);

            auto compileWithSwap = [&](int swapIdx, uint32_t& outBatches) -> bool {
                g.BeginFrame();
                for (uint32_t i = 0u; i < 100u; ++i) {
                    const auto w = render::PackMaterialInlineWord2D({static_cast<float>(i) / 99.0f, 0.0f, 1.0f, 0u});
                    if (w.IsErr()) return false;
                    render::DrawSubmitOptions opts{};
                    opts.pipeline = gpu.m_pipeMatPremul;
                    opts.materialBindingId = (static_cast<int>(i) == swapIdx) ? idB.Value() : idA.Value();
                    opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
                    opts.usesInlineParamStream = true;
                    opts.inlineParamWord = w.Value();
                    if (g.DrawImage(srcTex.handle, Rect2(Vec2(0, 0), Vec2(1, 1)),
                                    Rect2(Vec2(static_cast<float>(i % 10u) * 24.0f, static_cast<float>(i / 10u) * 12.0f),
                                          Vec2(20.0f, 10.0f)),
                                    0.0f, 0.0f, 0xFFFFFFFFu, opts)
                            .IsErr()) {
                        return false;
                    }
                }
                if (batcher.Compile(g, render::BatcherConfig{}).IsErr()) return false;
                outBatches = static_cast<uint32_t>(batcher.Batches().Size());
                return true;
            };
            if (idA.IsOk() && idB.IsOk() && compileWithSwap(-1, b1) && compileWithSwap(49, b2) &&
                compileWithSwap(-1, b3)) {
                batchContractOk = (b1 == 1u && b2 == 3u && b3 == 1u);
            }
        }
    }
    {
        render::MaterialParamPagePool2D pool;
        if (pool.Initialize(alloc, 4u).IsOk()) {
            render::MaterialParamPageDesc2D pDesc{};
            pDesc.deviceEpoch = dev.GetEpoch();
            pDesc.frameSlot = 0u;
            pDesc.widthTexels = render::kDefaultParamPageWidthTexels;
            pDesc.heightRows = 2u;
            pDesc.rowStrideBytes = render::kDefaultParamRowStrideBytes;
            pDesc.texture = maskATex.handle;
            pDesc.view = maskAView.handle;
            pDesc.sampler = gpu.m_nearestSampler;
            const auto pageRes = pool.CreatePage(pDesc);
            if (pageRes.IsOk() && pool.BeginCandidateFrame(dev.GetEpoch(), 0u).IsOk()) {
                uint8_t rowBytes[render::kDefaultParamRowStrideBytes]{};
                const auto row0 = pool.ReserveRowOnPage(pageRes.Value(), Span<const uint8_t>(rowBytes, sizeof(rowBytes)));
                if (row0.IsOk()) {
                    const auto oobRead = pool.ValidateRead(pageRes.Value(), row0.Value().pageGeneration, dev.GetEpoch(), 1u, 1u);
                    pool.RollbackCandidateFrame();
                    render::MaterialParamUploadRange2D ranges[2]{};
                    uint64_t totalUploadBytes = 1u;
                    const auto collected = pool.CollectUploadRanges(Span<render::MaterialParamUploadRange2D>(ranges, 2u),
                                                                    &totalUploadBytes);
                    oobZeroUploadOk = oobRead.IsErr() && collected.IsOk() && collected.Value() == 0u &&
                                      totalUploadBytes == 0u && pool.ComputeDirtyUploadBytes() == 0u;
                }
            }
        }
    }
    const bool v02ContractOk = batchContractOk && oobZeroUploadOk;

    // Build 100 visible non-overlapping instances: [0..44] MatA, [45..54] MatB (10 middle instances), [55..99] MatA -> 3 real GPU draw calls!
    Array<render::Instance2D> instances(alloc);
    Array<uint32_t> paramWords(alloc);
    if (!instances.Reserve(100u) || !paramWords.Reserve(100u)) return false;
    for (uint32_t i = 0u; i < 100u; ++i) {
        const uint32_t col = i % 10u;
        const uint32_t row = i / 10u;
        render::Instance2D inst{};
        inst.x = 18.0f + static_cast<float>(col) * 24.0f;
        inst.y = 9.0f + static_cast<float>(row) * 12.0f;
        inst.sx = 20.0f;
        inst.sy = 10.0f;
        inst.colorRGBA = render::PackRGBA8(255u, 255u, 255u, 255u);
        inst.u0 = 0.0f;
        inst.v0 = 0.0f;
        inst.u1 = 1.0f;
        inst.v1 = 1.0f;
        const float flash = static_cast<float>(col) / 12.0f;
        const float dissolve = (row % 3u == 1u) ? 0.35f : ((row % 3u == 2u) ? 0.65f : 0.0f);
        const float opacity = (row % 2u == 0u) ? 1.0f : 0.75f;
        const uint8_t style = (row == 3u || row == 7u) ? 1u : 0u;
        const auto packed = render::PackMaterialInlineWord2D({flash, dissolve, opacity, style});
        if (packed.IsErr()) return false;
        (void)instances.TryPushBack(inst);
        (void)paramWords.TryPushBack(packed.Value());
    }

    const Float4 flashTintA{1.0f, 1.0f, 1.0f, 1.0f};        // Material A: flash-white
    const Float4 flashTintB{1.0f, 0.5f, 0.25f, 1.0f};       // Material B: warm flash + vertical dissolve mask
    MatFrameUbo uboA{};
    uboA.viewport = Float4{2.0f / static_cast<float>(kW), 0.0f, -1.0f, 0.0f};
    uboA.viewportY = Float4{0.0f, -2.0f / static_cast<float>(kH), 1.0f, 0.0f};
    uboA.flashTint = flashTintA;
    MatFrameUbo uboB = uboA;
    uboB.flashTint = flashTintB;

    // CPU reference (exact transparent (0,0,0,0) bg!)
    CpuTexture cpuRef(alloc);
    if (!cpuRef.Allocate(kW, kH, 0u, 0u, 0u, 0u)) return false;
    RasterizeMaterialQuadsCpu(cpuRef, srcCpu, maskACpu, Span<const render::Instance2D>(instances.Data(), 45u),
                              Span<const uint32_t>(paramWords.Data(), 45u), flashTintA);
    RasterizeMaterialQuadsCpu(cpuRef, srcCpu, maskBCpu, Span<const render::Instance2D>(instances.Data() + 45u, 10u),
                              Span<const uint32_t>(paramWords.Data() + 45u, 10u), flashTintB);
    RasterizeMaterialQuadsCpu(cpuRef, srcCpu, maskACpu, Span<const render::Instance2D>(instances.Data() + 55u, 45u),
                              Span<const uint32_t>(paramWords.Data() + 55u, 45u), flashTintA);

    // Fullscreen transparent clear quad (avoids D3D12 clear-value warning while producing exact (0,0,0,0) background!)
    Array<render::Vertex2D> clearVerts(alloc);
    Array<uint16_t> clearIdx(alloc);
    if (!AppendRectQuad(clearVerts, clearIdx, 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0x00000000u)) {
        return false;
    }

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    bool ok = gpu.WriteMeshUbo(0u, gpu.MakeMeshUbo(kW, kH, false)) && gpu.WriteMatUbo(1u, uboA) &&
              gpu.WriteMatUbo(2u, uboB) &&
              dev.WriteBuffer(gpu.m_vb, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(clearVerts.Data()),
                                                  clearVerts.Size() * sizeof(render::Vertex2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_ib, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(clearIdx.Data()),
                                                  clearIdx.Size() * sizeof(uint16_t)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_instBuf, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(instances.Data()),
                                                  instances.Size() * sizeof(render::Instance2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_paramBuf, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(paramWords.Data()),
                                                  paramWords.Size() * sizeof(uint32_t)))
                  .IsOk();

    if (ok) {
        rhi::CommandEncoder enc;
        ok = enc.Initialize(dev, alloc).IsOk();
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rtView.handle;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        colorAtt.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("V02_pass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        ok = ok && enc.BeginRenderPass(passDesc).IsOk();
        // Opaque clear to (0,0,0,0)
        ok = ok && enc.SetPipeline(gpu.m_pipeMeshOpaque).IsOk() && enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() &&
             enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() && enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
             enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, 0u, 0, 0u).IsOk();
        // Batch 0: Material A [0..45)
        ok = ok && enc.SetPipeline(gpu.m_pipeMatPremul).IsOk() && enc.SetBindGroup(0u, bgMatA.handle).IsOk() &&
             enc.SetBindGroup(1u, gpu.m_uboBgs[1]).IsOk() && enc.SetVertexBuffer(0u, gpu.m_instBuf, 0u).IsOk() &&
             enc.SetVertexBuffer(1u, gpu.m_paramBuf, 0u).IsOk() && enc.Draw(6u, 45u, 0u, 0u).IsOk();
        // Batch 1: Material B [45..55)
        ok = ok && enc.SetBindGroup(0u, bgMatB.handle).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[2]).IsOk() &&
             enc.SetVertexBuffer(0u, gpu.m_instBuf, 45u * sizeof(render::Instance2D)).IsOk() &&
             enc.SetVertexBuffer(1u, gpu.m_paramBuf, 45u * sizeof(uint32_t)).IsOk() && enc.Draw(6u, 10u, 0u, 0u).IsOk();
        // Batch 2: Material A [55..100)
        ok = ok && enc.SetBindGroup(0u, bgMatA.handle).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[1]).IsOk() &&
             enc.SetVertexBuffer(0u, gpu.m_instBuf, 55u * sizeof(render::Instance2D)).IsOk() &&
             enc.SetVertexBuffer(1u, gpu.m_paramBuf, 55u * sizeof(uint32_t)).IsOk() && enc.Draw(6u, 45u, 0u, 0u).IsOk();
        ok = ok && enc.EndRenderPass().IsOk();
        auto cb = enc.Finish();
        if (cb.IsErr()) {
            printf("FAIL scene enc.Finish err=%.*s pos=%u\n", static_cast<int>(cb.GetError().message.Size()),
                   cb.GetError().message.Data(), cb.GetError().position);
            ok = false;
        } else {
            auto sub = dev.Submit(cb.Value());
            if (sub.IsErr()) {
                printf("FAIL scene dev.Submit err=%.*s pos=%u\n", static_cast<int>(sub.GetError().message.Size()),
                       sub.GetError().message.Data(), sub.GetError().position);
                ok = false;
            } else {
                auto wi = dev.WaitIdle();
                if (wi.IsErr()) {
                    printf("FAIL scene WaitIdle err=%.*s\n", static_cast<int>(wi.GetError().message.Size()),
                           wi.GetError().message.Data());
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        printf("FAIL scene ok=false\n");
    }
    const double renderMs = ElapsedMsClamped(t0, gpu.m_ops.nowMs(gpu.m_ops.userCtx));

    char details[320]{};
    snprintf(details, sizeof(details),
             "instances=100 dual_materials=2 batcher_1_3_1=%u/%u/%u oob_zero_upload=%d gpu_draws=3", b1, b2, b3,
             oobZeroUploadOk ? 1 : 0);
    return ok && FinalizeCapture(gpu, outCap, "V02_dual_materials", "normal", "V02_dual_materials", kW, kH,
                                 rtTex.handle, cpuRef, renderMs, v02ContractOk, details);
}

// ===========================================================================
// Scene 2: V05 Sprite FlipX / Pivot / 90° CW Half-Res Rotated Atlas (+ Negative Broken FlipX)
// ===========================================================================
inline bool RunSceneV05(ParityGpuContext& gpu, AllocatorContext alloc, bool breakFlipX,
                        ParitySceneCapture& outCap) noexcept {
    constexpr uint32_t kW = 256u;
    constexpr uint32_t kH = 160u;
    rhi::IDevice& dev = *gpu.m_ops.device;

    // Build exact P00 spriteV05MappingVector NSM1 + NAT2 rotated 90° CW half-res atlas (64x32 page, rect (12,4,10,20)):
    // Logical source 100x60, crop (10,8,40,20), pivot (0.25, 0.5), target (200,120).
    // Atlas texel mapping for 90 deg CW rotated tile (x=12, y=4, w=10, h=20):
    //   source (10,8) TL -> atlas (22,4); source (50,8) TR -> atlas (22,24);
    //   source (50,28) BR -> atlas (12,24); source (10,28) BL -> atlas (12,4).
    // So in atlas space: ax in [17..22) = top half of source (sy < 18), ax in [12..17) = bottom half (sy >= 18);
    //                    ay in [4..14)  = left half of source (sx < 30), ay in [14..24) = right half (sx >= 30)!
    CpuTexture atlasCpu(alloc);
    if (!atlasCpu.Allocate(64u, 32u, 0u, 0u, 0u, 0u)) return false;
    for (uint32_t ay = 4u; ay < 24u; ++ay) {
        for (uint32_t ax = 12u; ax < 22u; ++ax) {
            const bool isTop = (ax >= 17u);
            const bool isLeft = (ay < 14u);
            if (isTop && isLeft) atlasCpu.SetPixel(ax, ay, 232u, 40u, 40u, 255u);        // TL = Red
            else if (isTop && !isLeft) atlasCpu.SetPixel(ax, ay, 40u, 224u, 64u, 255u);  // TR = Green
            else if (!isTop && isLeft) atlasCpu.SetPixel(ax, ay, 40u, 88u, 236u, 255u);  // BL = Blue
            else atlasCpu.SetPixel(ax, ay, 240u, 212u, 40u, 255u);                       // BR = Yellow
        }
    }

    ScopedSceneDrain drain(dev);
    ScopedTextureHandle atlasTex(dev), rtTex(dev);
    ScopedTextureViewHandle atlasView(dev), rtView(dev);
    ScopedBindGroupHandle bgAtlas(dev);
    if (!gpu.CreateSampledTex(atlasCpu, atlasTex.handle, atlasView.handle) ||
        !gpu.CreateColorRT(kW, kH, rtTex.handle, rtView.handle)) {
        return false;
    }
    bgAtlas.handle = gpu.CreateMeshTexBindGroup(atlasView.handle);
    if (!bgAtlas.handle.IsValid()) return false;

    using namespace nova::presentation::sprites;
    constexpr uint64_t kSpriteGuid = UINT64_C(0x0050000000000005);
    const Nat2SerializePageInput pages[1] = {Nat2SerializePageInput{64u, 32u, {}}};
    const Nat2TileDesc tiles[1] = {Nat2TileDesc{kSpriteGuid, 12u, 4u, 10u, 20u, 0u}};
    Nsm1SerializeRowInput rowIn{};
    rowIn.row.spriteGuid = kSpriteGuid;
    rowIn.row.sourceTextureGuid = UINT64_C(0x7005);
    rowIn.row.sliceW = 100u;
    rowIn.row.sliceH = 60u;
    rowIn.row.cropX = 10u;
    rowIn.row.cropY = 8u;
    rowIn.row.cropW = 40u;
    rowIn.row.cropH = 20u;
    rowIn.row.pixelsPerUnit = 1.0f;
    rowIn.row.pivotX = 0.25f;
    rowIn.row.pivotY = 0.5f;
    rowIn.row.scaleNum = 1u;
    rowIn.row.scaleDen = 2u; // half-res!
    rowIn.row.flags = kNsm1FlagRotated90CW;

    auto nat2Bytes = SerializeNat2(kNat2FlagPremultiplied, Span<const Nat2SerializePageInput>(pages, 1u),
                                   Span<const Nat2TileDesc>(tiles, 1u), alloc);
    if (nat2Bytes.IsErr()) return false;
    auto nat2 = ParseNat2(nat2Bytes.Value().AsSpan(), alloc);
    if (nat2.IsErr()) return false;
    Nsm1Header hdr{};
    hdr.variant = 0u;
    hdr.atlasGuid = UINT64_C(0xA005);
    hdr.nat2Sha256 = ComputeSha256(nat2Bytes.Value().AsSpan());
    auto nsm1Bytes = SerializeNsm1(hdr, Span<const Nsm1SerializeRowInput>(&rowIn, 1u), true, alloc);
    if (nsm1Bytes.IsErr()) return false;
    auto nsm1 = ParseNsm1(nsm1Bytes.Value().AsSpan(), alloc);
    if (nsm1.IsErr()) return false;
    auto bound = BindNsm1WithNat2(nsm1.Value(), &nat2.Value(), nat2Bytes.Value().AsSpan(), alloc);
    if (bound.IsErr()) return false;

    SpriteBindingCache cache;
    if (cache.Initialize(alloc, dev.GetEpoch()).IsErr()) return false;
    const rhi::TextureHandle pageHandles[1] = {atlasTex.handle};
    if (cache.CommitAtlasDirect(static_cast<BoundSpriteAtlas&&>(bound.Value()), 1u,
                                Span<const rhi::TextureHandle>(pageHandles, 1u), dev.GetEpoch())
            .IsErr()) {
        return false;
    }
    const SpriteResolveOutcome resolved = cache.ResolveImageRef(SpriteImageRef::MakeSprite(kSpriteGuid));
    if (!resolved.IsReady()) return false;

    // Verify canonical P00 geometry coordinates: (-30,-44)->(30,-44), rotated +90 deg center -> (24,-10)!
    SpriteStyle styleUnflipped{};
    styleUnflipped.useExplicitSize = true;
    styleUnflipped.explicitSize = Vec2(200.0f, 120.0f);
    SpriteStyle styleFlipped = styleUnflipped;
    styleFlipped.flipX = true;

    SpriteGeometryBudget budget{};
    SpriteGeometryOutput gUnflipped{}, gFlipped{}, gFlipRot{};
    const float kHalfPi = 1.5707963267948966f;
    const bool extOk =
        ExtractSpriteGeometry(resolved.source, Transform2D::Translation(Vec2(64.0f, 64.0f)), styleUnflipped, budget,
                              alloc, gUnflipped)
            .IsOk() &&
        ExtractSpriteGeometry(resolved.source, Transform2D::Translation(Vec2(180.0f, 64.0f)),
                              breakFlipX ? styleUnflipped : styleFlipped, budget, alloc, gFlipped)
            .IsOk() &&
        ExtractSpriteGeometry(resolved.source,
                              Transform2D::Translation(Vec2(128.0f, 120.0f)).Compose(Transform2D::Rotation(kHalfPi)),
                              breakFlipX ? styleUnflipped : styleFlipped, budget, alloc, gFlipRot)
            .IsOk();
    if (!extOk) return false;

    // Check unflipped TL=(-30,-44)+64=(34,20) and flipped TL=(30,-44)+180=(210,20), rotated center=(128+24,120-10)=(152,110)!
    const bool contractOk =
        gUnflipped.path == SpriteGeometryPath::IndexedMesh20B && gFlipped.path == SpriteGeometryPath::IndexedMesh20B &&
        AbsF(gUnflipped.vertices[0].x - 34.0f) < 1e-3f && AbsF(gUnflipped.vertices[0].y - 20.0f) < 1e-3f &&
        (breakFlipX || (AbsF(gFlipped.vertices[0].x - 210.0f) < 1e-3f &&
                        AbsF(((gFlipRot.vertices[0].x + gFlipRot.vertices[2].x) * 0.5f) - 152.0f) < 1e-2f &&
                        AbsF(((gFlipRot.vertices[0].y + gFlipRot.vertices[2].y) * 0.5f) - 110.0f) < 1e-2f));

    // Combine all 3 extracted sprite meshes into one vertex/index buffer!
    Array<render::Vertex2D> verts(alloc);
    Array<uint16_t> idx(alloc);
    // Reserve quad 0 for opaque transparent-bg clear (verts 0..3, idx 0..5)
    if (!AppendRectQuad(verts, idx, 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0x00000000u)) {
        return false;
    }
    const uint32_t spriteFirstIndex = static_cast<uint32_t>(idx.Size());
    auto appendGeom = [&](const SpriteGeometryOutput& g) -> bool {
        if (verts.Size() + g.vertices.Size() > 65535u) return false;
        const uint16_t base = static_cast<uint16_t>(verts.Size());
        for (size_t i = 0u; i < g.vertices.Size(); ++i) {
            if (!PushGrow(verts, g.vertices[i])) return false;
        }
        for (size_t i = 0u; i < g.indices.Size(); ++i) {
            if (!PushGrow(idx, static_cast<uint16_t>(base + g.indices[i]))) return false;
        }
        return true;
    };
    if (!appendGeom(gUnflipped) || !appendGeom(gFlipped) || !appendGeom(gFlipRot)) return false;
    const uint32_t spriteIndexCount = static_cast<uint32_t>(idx.Size()) - spriteFirstIndex;

    // CPU reference ALWAYS uses the CORRECT (non-broken) flipped geometry for golden comparison!
    CpuTexture cpuRef(alloc);
    if (!cpuRef.Allocate(kW, kH, 0u, 0u, 0u, 0u)) return false;
    {
        Array<render::Vertex2D> refVerts(alloc);
        Array<uint16_t> refIdx(alloc);
        auto appendRef = [&](const SpriteGeometryOutput& g) {
            const uint16_t base = static_cast<uint16_t>(refVerts.Size());
            for (size_t i = 0u; i < g.vertices.Size(); ++i) (void)PushGrow(refVerts, g.vertices[i]);
            for (size_t i = 0u; i < g.indices.Size(); ++i) {
                (void)PushGrow(refIdx, static_cast<uint16_t>(base + g.indices[i]));
            }
        };
        appendRef(gUnflipped);
        if (breakFlipX) {
            SpriteGeometryOutput refFlipped{}, refFlipRot{};
            if (ExtractSpriteGeometry(resolved.source, Transform2D::Translation(Vec2(180.0f, 64.0f)), styleFlipped,
                                      budget, alloc, refFlipped)
                    .IsErr() ||
                ExtractSpriteGeometry(resolved.source,
                                      Transform2D::Translation(Vec2(128.0f, 120.0f)).Compose(Transform2D::Rotation(kHalfPi)),
                                      styleFlipped, budget, alloc, refFlipRot)
                    .IsErr()) {
                return false;
            }
            appendRef(refFlipped);
            appendRef(refFlipRot);
        } else {
            appendRef(gFlipped);
            appendRef(gFlipRot);
        }
        CpuDrawState ds{};
        ds.blendMode = render::BlendMode2D::PremultipliedAlpha;
        RasterizeMeshCpu(cpuRef, nullptr, atlasCpu, refVerts.AsSpan(), refIdx.AsSpan(), ds);
    }

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    bool ok = gpu.WriteMeshUbo(0u, gpu.MakeMeshUbo(kW, kH, false)) &&
              dev.WriteBuffer(gpu.m_vb, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts.Data()),
                                                  verts.Size() * sizeof(render::Vertex2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_ib, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx.Data()),
                                                  idx.Size() * sizeof(uint16_t)))
                  .IsOk();
    if (ok) {
        rhi::CommandEncoder enc;
        ok = enc.Initialize(dev, alloc).IsOk();
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rtView.handle;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        colorAtt.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("V05_pass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        ok = ok && enc.BeginRenderPass(passDesc).IsOk() && enc.SetPipeline(gpu.m_pipeMeshOpaque).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
             enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, 0u, 0, 0u).IsOk() && enc.SetPipeline(gpu.m_pipeMeshPremul).IsOk() &&
             enc.SetBindGroup(0u, bgAtlas.handle).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.DrawIndexed(spriteIndexCount, 1u, spriteFirstIndex, 0, 0u).IsOk() &&
             enc.EndRenderPass().IsOk();
        auto cb = enc.Finish();
        if (cb.IsErr()) {
            printf("FAIL scene enc.Finish err=%.*s pos=%u\n", static_cast<int>(cb.GetError().message.Size()),
                   cb.GetError().message.Data(), cb.GetError().position);
            ok = false;
        } else {
            auto sub = dev.Submit(cb.Value());
            if (sub.IsErr()) {
                printf("FAIL scene dev.Submit err=%.*s pos=%u\n", static_cast<int>(sub.GetError().message.Size()),
                       sub.GetError().message.Data(), sub.GetError().position);
                ok = false;
            } else {
                auto wi = dev.WaitIdle();
                if (wi.IsErr()) {
                    printf("FAIL scene WaitIdle err=%.*s\n", static_cast<int>(wi.GetError().message.Size()),
                           wi.GetError().message.Data());
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        printf("FAIL scene ok=false\n");
    }
    const double renderMs = ElapsedMsClamped(t0, gpu.m_ops.nowMs(gpu.m_ops.userCtx));

    char details[320]{};
    snprintf(details, sizeof(details),
             "nsm1_nat2_rot90cw=1 unflipped_tl=(%.1f,%.1f) flipped_tl=(%.1f,%.1f) break_flipx=%d",
             gUnflipped.vertices[0].x, gUnflipped.vertices[0].y, gFlipped.vertices[0].x, gFlipped.vertices[0].y,
             breakFlipX ? 1 : 0);
    return ok && FinalizeCapture(gpu, outCap, breakFlipX ? "NEG_V05_broken_flipx" : "V05_sprite_flip_pivot_rotated",
                                 breakFlipX ? "negative" : "normal", "V05_sprite_flip_pivot_rotated", kW, kH,
                                 rtTex.handle, cpuRef, renderMs, contractOk, details);
}

// ===========================================================================
// Scene 3: V06 SortingGroups + Semi-Transparent Interleaving (3 order panels)
// ===========================================================================
inline bool RunSceneV06(ParityGpuContext& gpu, AllocatorContext alloc, ParitySceneCapture& outCap) noexcept {
    constexpr uint32_t kW = 256u;
    constexpr uint32_t kH = 128u;
    rhi::IDevice& dev = *gpu.m_ops.device;

    // Real SortingDomain2D walkthrough (order-mask.md §3): 9 parts (AC,AT,AW,AH, G, BC,BT,BW,BH).
    render::SortingDomain2D sorter;
    if (sorter.Initialize(alloc, 32u, 64u).IsErr()) return false;

    // Premultiplied semi-transparent colors (alpha = 128 ~ 0.5) so EVERY draw-order swap visibly changes RGB!
    const uint32_t partColors[9] = {
        render::PackRGBA8(120u, 16u, 16u, 128u), // 0: AC (A cloak - deep red)
        render::PackRGBA8(128u, 48u, 16u, 128u), // 1: AT (A torso - vermilion)
        render::PackRGBA8(128u, 88u, 16u, 128u), // 2: AW (A weapon - amber)
        render::PackRGBA8(128u, 112u, 32u, 128u),// 3: AH (A hand - gold)
        render::PackRGBA8(16u, 128u, 24u, 128u), // 4: G  (loose grass - emerald)
        render::PackRGBA8(16u, 24u, 128u, 128u), // 5: BC (B cloak - deep blue)
        render::PackRGBA8(16u, 64u, 128u, 128u), // 6: BT (B torso - cobalt)
        render::PackRGBA8(16u, 104u, 128u, 128u),// 7: BW (B weapon - cyan)
        render::PackRGBA8(48u, 120u, 128u, 128u),// 8: BH (B hand - sky)
    };

    // Part local rects within each 72x104 panel (all overlap in the center [18..54, 24..80] so order decides final color!)
    struct LocalRect { float x0, y0, x1, y1; };
    const LocalRect partRects[9] = {
        {4.0f,  8.0f,  52.0f, 72.0f}, // AC
        {10.0f, 14.0f, 56.0f, 76.0f}, // AT
        {14.0f, 18.0f, 60.0f, 80.0f}, // AW
        {18.0f, 22.0f, 62.0f, 84.0f}, // AH
        {8.0f,  32.0f, 64.0f, 92.0f}, // G
        {20.0f, 12.0f, 68.0f, 76.0f}, // BC
        {16.0f, 18.0f, 64.0f, 82.0f}, // BT
        {12.0f, 24.0f, 60.0f, 88.0f}, // BW
        {8.0f,  28.0f, 56.0f, 96.0f}, // BH
    };

    Array<render::Vertex2D> verts(alloc);
    Array<uint16_t> idx(alloc);
    if (!AppendRectQuad(verts, idx, 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0x00000000u)) {
        return false;
    }
    const uint32_t drawFirstIdx = static_cast<uint32_t>(idx.Size());

    struct PanelCfg { float offsetX; float aY; float bY; bool bcSortAtRoot; uint32_t expectedFirst; uint32_t expectedLast; };
    const PanelCfg panels[3] = {
        {8.0f,   100.0f, 120.0f, false, 0u, 8u}, // Row 1: AC..AH, G, BC..BH
        {92.0f,  120.0f, 100.0f, false, 5u, 3u}, // Row 2: BC..BH, G, AC..AH
        {176.0f, 110.0f, 110.0f, true,  5u, 4u}, // Row 4: BC, AC..AH, BT..BH, G (tie-break + sortAtRoot!)
    };

    auto makeGroup = [](uint32_t groupId, uint32_t parentGroupId, int16_t layer, int16_t orderInLayer,
                        float anchorY, render::SourceOrderKey2D srcOrder, uint32_t clipChainId,
                        bool sortAtRoot) noexcept -> render::SortingGroupNode2D {
        render::SortingGroupNode2D node{};
        node.groupId = groupId;
        node.parentGroupId = parentGroupId;
        node.sortingLayer = layer;
        node.orderInLayer = orderInLayer;
        node.childSortMode = render::SortingMode2D::NormalPainterOrder;
        node.childAxis = render::SortAxis2D{0.0f, 1.0f};
        node.childYSortRange = render::YSortRange2D{};
        node.anchorPos = Vec2(0.0f, anchorY);
        node.zDepth = 0.0f;
        node.sourceOrder = srcOrder;
        node.explicitClipChainId = clipChainId;
        node.enabled = true;
        node.sortAtRoot = sortAtRoot;
        return node;
    };
    auto makeLeaf = [](uint32_t itemIndex, uint32_t parentGroupId, int16_t layer, float anchorY,
                       render::SourceOrderKey2D srcOrder) noexcept -> render::SortingLeafItem2D {
        render::SortingLeafItem2D leaf{};
        leaf.itemIndex = itemIndex;
        leaf.parentGroupId = parentGroupId;
        leaf.sortingLayer = layer;
        leaf.orderInLayer = 0;
        leaf.anchorPos = Vec2(0.0f, anchorY);
        leaf.zDepth = 0.0f;
        leaf.sourceOrder = srcOrder;
        leaf.explicitClipChainId = 0u;
        leaf.maskInteraction = 0u;
        leaf.isOpaque = false;
        leaf.visible = true;
        return leaf;
    };

    bool contractOk = true;
    uint64_t hashForward = 0u;
    uint64_t hashReversed = 0u;
    for (uint32_t p = 0u; p < 3u; ++p) {
        const PanelCfg& pc = panels[p];
        render::SortingDomainDesc2D dom{};
        dom.canvasId = 1u;
        dom.viewportId = 1u;
        dom.rootSortMode = render::SortingMode2D::LocalAxisProjection;
        dom.rootAxis = render::SortAxis2D{0.0f, 1.0f};

        render::SortingGroupNode2D groups[4]{};
        groups[0] = makeGroup(1u, 0u, 2, 0, pc.aY, {10u, 0u, 0u}, 11u, false);
        groups[1] = makeGroup(2u, 1u, 2, -1, pc.aY, {10u, 1u, 0u}, 0u, false);
        groups[2] = makeGroup(3u, 0u, 2, 0, pc.bY, {20u, 0u, 0u}, 77u, false);
        groups[3] = makeGroup(4u, 3u, 2, -1, pc.bY, {20u, 1u, 0u}, 0u, pc.bcSortAtRoot);

        render::SortingLeafItem2D leaves[9]{};
        leaves[0] = makeLeaf(0u, 2u, 2, pc.aY, {10u, 1u, 1u});
        leaves[1] = makeLeaf(1u, 1u, 2, pc.aY, {10u, 2u, 0u});
        leaves[2] = makeLeaf(2u, 1u, 2, pc.aY, {10u, 2u, 1u});
        leaves[3] = makeLeaf(3u, 1u, 2, pc.aY, {10u, 2u, 2u});
        leaves[4] = makeLeaf(4u, 0u, 2, 110.0f, {30u, 0u, 0u});
        leaves[5] = makeLeaf(5u, 4u, 2, pc.bY, {20u, 1u, 1u});
        leaves[6] = makeLeaf(6u, 3u, 2, pc.bY, {20u, 2u, 0u});
        leaves[7] = makeLeaf(7u, 3u, 2, pc.bY, {20u, 2u, 1u});
        leaves[8] = makeLeaf(8u, 3u, 2, pc.bY, {20u, 2u, 2u});

        if (sorter.BuildPlan(dom, Span<const render::SortingGroupNode2D>(groups, 4u),
                             Span<const render::SortingLeafItem2D>(leaves, 9u))
                .IsErr()) {
            return false;
        }
        if (sorter.Entries().Size() != 9u || sorter.Entries()[0].itemIndex != pc.expectedFirst ||
            sorter.Entries()[8].itemIndex != pc.expectedLast) {
            contractOk = false;
        }
        if (p == 0u) {
            hashForward = sorter.OrderHash();
            for (size_t k = 0u; k < 4u; ++k) {
                render::SortingLeafItem2D tmp = leaves[k];
                leaves[k] = leaves[8u - k];
                leaves[8u - k] = tmp;
            }
            if (sorter.BuildPlan(dom, Span<const render::SortingGroupNode2D>(groups, 4u),
                                 Span<const render::SortingLeafItem2D>(leaves, 9u))
                    .IsErr()) {
                return false;
            }
            hashReversed = sorter.OrderHash();
            if (hashForward != hashReversed) contractOk = false;
        }
        for (size_t k = 0u; k < sorter.Entries().Size(); ++k) {
            const uint32_t partId = sorter.Entries()[k].itemIndex;
            const LocalRect& lr = partRects[partId];
            if (!AppendRectQuad(verts, idx, pc.offsetX + lr.x0, 12.0f + lr.y0, pc.offsetX + lr.x1, 12.0f + lr.y1,
                                partColors[partId])) {
                return false;
            }
        }
    }
    const uint32_t drawIdxCount = static_cast<uint32_t>(idx.Size()) - drawFirstIdx;

    CpuTexture whiteCpu(alloc);
    CpuTexture cpuRef(alloc);
    if (!whiteCpu.Allocate(1u, 1u, 255u, 255u, 255u, 255u) || !cpuRef.Allocate(kW, kH, 0u, 0u, 0u, 0u)) return false;
    {
        CpuDrawState ds{};
        ds.blendMode = render::BlendMode2D::PremultipliedAlpha;
        RasterizeMeshCpu(cpuRef, nullptr, whiteCpu, verts.AsSpan(),
                         Span<const uint16_t>(idx.Data() + drawFirstIdx, drawIdxCount), ds);
    }

    ScopedSceneDrain drain(dev);
    ScopedTextureHandle rtTex(dev);
    ScopedTextureViewHandle rtView(dev);
    if (!gpu.CreateColorRT(kW, kH, rtTex.handle, rtView.handle)) return false;

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    bool ok = gpu.WriteMeshUbo(0u, gpu.MakeMeshUbo(kW, kH, false)) &&
              dev.WriteBuffer(gpu.m_vb, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts.Data()),
                                                  verts.Size() * sizeof(render::Vertex2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_ib, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx.Data()),
                                                  idx.Size() * sizeof(uint16_t)))
                  .IsOk();
    if (ok) {
        rhi::CommandEncoder enc;
        ok = enc.Initialize(dev, alloc).IsOk();
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rtView.handle;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        colorAtt.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("V06_pass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        ok = ok && enc.BeginRenderPass(passDesc).IsOk() && enc.SetPipeline(gpu.m_pipeMeshOpaque).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
             enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, 0u, 0, 0u).IsOk() && enc.SetPipeline(gpu.m_pipeMeshPremul).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.DrawIndexed(drawIdxCount, 1u, drawFirstIdx, 0, 0u).IsOk() && enc.EndRenderPass().IsOk();
        auto cb = enc.Finish();
        if (cb.IsErr()) {
            printf("FAIL scene enc.Finish err=%.*s pos=%u\n", static_cast<int>(cb.GetError().message.Size()),
                   cb.GetError().message.Data(), cb.GetError().position);
            ok = false;
        } else {
            auto sub = dev.Submit(cb.Value());
            if (sub.IsErr()) {
                printf("FAIL scene dev.Submit err=%.*s pos=%u\n", static_cast<int>(sub.GetError().message.Size()),
                       sub.GetError().message.Data(), sub.GetError().position);
                ok = false;
            } else {
                auto wi = dev.WaitIdle();
                if (wi.IsErr()) {
                    printf("FAIL scene WaitIdle err=%.*s\n", static_cast<int>(wi.GetError().message.Size()),
                           wi.GetError().message.Data());
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        printf("FAIL scene ok=false\n");
    }
    const double renderMs = ElapsedMsClamped(t0, gpu.m_ops.nowMs(gpu.m_ops.userCtx));

    char details[320]{};
    snprintf(details, sizeof(details), "panels=3(row1,row2,row4_sortAtRoot) parts_per_panel=9 reverse_hash_match=%d",
             hashForward == hashReversed ? 1 : 0);
    return ok && FinalizeCapture(gpu, outCap, "V06_sorting_groups_interleave", "normal",
                                 "V06_sorting_groups_interleave", kW, kH, rtTex.handle, cpuRef, renderMs,
                                 contractOk, details);
}

// ===========================================================================
// Scene 4: V08 Nested Stencil + Hardware Scissor Rect + Soft-Edge Mask (+ Exhaustion Boundary & Broken Mask Negative)
// ===========================================================================
inline bool RunSceneV08(ParityGpuContext& gpu, AllocatorContext alloc, bool breakMask, const char* customName,
                        const char* customCategory, ParitySceneCapture& outCap) noexcept {
    constexpr uint32_t kW = 256u;
    constexpr uint32_t kH = 128u;
    rhi::IDevice& dev = *gpu.m_ops.device;

    // Exercise REAL MaskSweepResolver2D + StencilBitAllocator2D exhaustion boundary check!
    bool contractOk = false;
    {
        render::MaskSweepResolver2D resolver;
        if (resolver.Initialize(alloc, 32u).IsOk()) {
            render::SpriteMaskDef2D m1{};
            m1.maskId = 1u; m1.hasCustomRange = true; m1.backOrder = 1; m1.frontOrder = 3;
            m1.boundsRect = Rect2(Vec2(16.0f, 8.0f), Vec2(80.0f, 28.0f));
            render::SpriteMaskDef2D m2{};
            m2.maskId = 2u; m2.hasCustomRange = true; m2.backOrder = 3; m2.frontOrder = 5;
            m2.boundsRect = Rect2(Vec2(56.0f, 8.0f), Vec2(80.0f, 28.0f));
            const render::SpriteMaskDef2D both[2] = {m1, m2};
            const Rect2 parentRect(Vec2(16.0f, 8.0f), Vec2(144.0f, 28.0f));
            const render::MaskReceiver2D recs[1] = {{0u, 0, 3, render::MaskInteraction2D::VisibleInsideMask}};

            // Exhaust 2-bit allocator -> OutOfCapacity, then CoverageTarget fallback -> Ok, then release bit -> Stencil Ok!
            render::StencilBitAllocator2D smallAlloc(0x03u);
            const auto b0 = smallAlloc.AllocateBit();
            const auto b1 = smallAlloc.AllocateBit();
            render::MaskCapabilities2D noFb{};
            noFb.hasStencilAttachment = true;
            noFb.depthStencilFormat = rhi::Format::D24UnormS8Uint;
            noFb.allowCoverageTarget = false;
            const auto failRes = resolver.ResolveDomain(1u, 3u, 0x03u, 0x03u, &parentRect,
                                                        Span<const render::SpriteMaskDef2D>(both, 2u),
                                                        Span<const render::MaskReceiver2D>(recs, 1u), noFb, smallAlloc);
            render::MaskCapabilities2D withFb = noFb;
            withFb.allowCoverageTarget = true;
            withFb.availableCoverageTargets = 1u;
            const auto fbRes = resolver.ResolveDomain(1u, 3u, 0x03u, 0x03u, &parentRect,
                                                      Span<const render::SpriteMaskDef2D>(both, 2u),
                                                      Span<const render::MaskReceiver2D>(recs, 1u), withFb, smallAlloc);
            const bool relOk = b1.IsOk() && smallAlloc.ReleaseBit(b1.Value()).IsOk();
            const auto retryRes = resolver.ResolveDomain(1u, 2u, 0x01u, 0x01u, &parentRect,
                                                         Span<const render::SpriteMaskDef2D>(both, 2u),
                                                         Span<const render::MaskReceiver2D>(recs, 1u), noFb, smallAlloc);
            contractOk = b0.IsOk() && b1.IsOk() && failRes.Code() == ErrorCode::OutOfCapacity && fbRes.IsOk() &&
                         fbRes.Value().selectedPath == render::MaskResolutionPath2D::CoverageTarget && relOk &&
                         retryRes.IsOk() && retryRes.Value().selectedPath == render::MaskResolutionPath2D::Stencil &&
                         smallAlloc.UsedMask() == 0x01u;
        }
    }

    // Build geometry quads in one vertex/index buffer:
    //   q0: fullscreen transparent clear [0..256, 0..128]
    //   q1: Band1+Band2 parent stencil [16..160, 8..70] (writes parent bit 0x01)
    //   q2: Band1+Band2 M1 [16..96, 8..70] (writes child bit 0x02)
    //   q3: Band1+Band2 M2 [56..136, 8..70] (writes child bit 0x02 -> union [16..136)!)
    //   q4: Band1 receiver [8..168, 8..36] (green; clipped by scissor [16,8,144,28] + VisibleInsideMask!)
    //   q5: Band2 receiver [8..168, 42..70] (blue; clipped by scissor [16,42,144,28] + VisibleOutsideMask!)
    //   q6: Band3 clear child bit [0..168, 76..104]
    //   q7: Band3 parent stencil [24..144, 76..104] (writes parent bit 0x01)
    //   q8: Band3 child stencil [56..112, 76..104] (writes child bit 0x02)
    //   q9: Band3 IgnoreLocal receiver [16..160, 76..104] (red, respects parent [24..144) ignores child!)
    //   q10: Band3 VisibleInside receiver [16..160, 76..104] (yellow, requires parent & child [56..112)!)
    //   q11: Soft-edge mask panel [172..244, 16..112] (premul magenta with softMaskRect [176..240, 20..108], feather 16/16/12/12!)
    Array<render::Vertex2D> verts(alloc);
    Array<uint16_t> idx(alloc);
    bool quadAllocOk = true;
    auto addQuad = [&](float x0, float y0, float x1, float y1, uint32_t col) -> uint32_t {
        const uint32_t first = static_cast<uint32_t>(idx.Size());
        if (!AppendRectQuad(verts, idx, x0, y0, x1, y1, col)) quadAllocOk = false;
        return first;
    };
    const uint32_t qClear = addQuad(0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0x00000000u);
    const uint32_t qB12Parent = addQuad(16.0f, 8.0f, 160.0f, 70.0f, 0xFFFFFFFFu);
    const uint32_t qB12M1 = addQuad(16.0f, 8.0f, 96.0f, 70.0f, 0xFFFFFFFFu);
    const uint32_t qB12M2 = addQuad(56.0f, 8.0f, 136.0f, 70.0f, 0xFFFFFFFFu);
    const uint32_t qB1Recv = addQuad(8.0f, 8.0f, 168.0f, 36.0f, render::PackRGBA8(32u, 224u, 64u, 255u));
    const uint32_t qB2Recv = addQuad(8.0f, 42.0f, 168.0f, 70.0f, render::PackRGBA8(48u, 96u, 240u, 255u));
    const uint32_t qB3ClearC = addQuad(0.0f, 76.0f, 168.0f, 104.0f, 0xFFFFFFFFu);
    const uint32_t qB3Parent = addQuad(24.0f, 76.0f, 144.0f, 104.0f, 0xFFFFFFFFu);
    const uint32_t qB3Child = addQuad(56.0f, 76.0f, 112.0f, 104.0f, 0xFFFFFFFFu);
    const uint32_t qB3Ign = addQuad(16.0f, 76.0f, 160.0f, 104.0f, render::PackRGBA8(204u, 48u, 48u, 255u));
    const uint32_t qB3In = addQuad(16.0f, 76.0f, 160.0f, 104.0f, render::PackRGBA8(240u, 220u, 40u, 255u));
    const uint32_t qSoft = addQuad(172.0f, 16.0f, 244.0f, 112.0f, render::PackRGBA8(192u, 64u, 224u, 255u));
    if (!quadAllocOk) return false;

    MeshFrameUbo uboNormal = gpu.MakeMeshUbo(kW, kH, false);
    MeshFrameUbo uboSoft = uboNormal;
    uboSoft.softMaskRect = Float4{176.0f, 20.0f, 240.0f, 108.0f};
    uboSoft.softMaskFeather = Float4{16.0f, 16.0f, 12.0f, 12.0f};

    // CPU reference (ALWAYS renders exact masked reference!)
    CpuTexture whiteCpu(alloc);
    CpuTexture cpuRef(alloc);
    CpuStencilTarget cpuStencil(alloc);
    if (!whiteCpu.Allocate(1u, 1u, 255u, 255u, 255u, 255u) || !cpuRef.Allocate(kW, kH, 0u, 0u, 0u, 0u) ||
        !cpuStencil.Allocate(kW, kH, 0u)) {
        return false;
    }
    {
        auto cpuDraw = [&](uint32_t firstIdx, const CpuDrawState& st) {
            RasterizeMeshCpu(cpuRef, &cpuStencil, whiteCpu, verts.AsSpan(),
                             Span<const uint16_t>(idx.Data() + firstIdx, 6u), st);
        };
        CpuDrawState writeP{};
        writeP.colorWriteMask = 0u; writeP.stencilEnabled = true; writeP.stencilCompare = rhi::CompareOp::Equal;
        writeP.stencilPassOp = rhi::StencilOp::Replace; writeP.stencilReadMask = 0u; writeP.stencilWriteMask = 0x01u;
        writeP.stencilRef = 0x01u;

        CpuDrawState writeC{};
        writeC.colorWriteMask = 0u; writeC.stencilEnabled = true; writeC.stencilCompare = rhi::CompareOp::Equal;
        writeC.stencilPassOp = rhi::StencilOp::Replace; writeC.stencilReadMask = 0x01u; writeC.stencilWriteMask = 0x02u;
        writeC.stencilRef = 0x03u;

        CpuDrawState clearC{};
        clearC.colorWriteMask = 0u; clearC.stencilEnabled = true; clearC.stencilCompare = rhi::CompareOp::Always;
        clearC.stencilPassOp = rhi::StencilOp::Zero; clearC.stencilReadMask = 0u; clearC.stencilWriteMask = 0x02u;
        clearC.stencilRef = 0u;

        CpuDrawState testIn{};
        testIn.stencilEnabled = true; testIn.stencilCompare = rhi::CompareOp::Equal;
        testIn.stencilPassOp = rhi::StencilOp::Keep; testIn.stencilReadMask = 0x03u; testIn.stencilWriteMask = 0u;
        testIn.stencilRef = 0x03u;

        CpuDrawState testOut = testIn;
        testOut.stencilRef = 0x01u;

        CpuDrawState testIgn = testIn;
        testIgn.stencilReadMask = 0x01u;
        testIgn.stencilRef = 0x01u;

        cpuDraw(qB12Parent, writeP);
        cpuDraw(qB12M1, writeC);
        cpuDraw(qB12M2, writeC);
        testIn.useScissor = true; testIn.scissor = {16, 8, 144u, 28u};
        cpuDraw(qB1Recv, testIn);
        testOut.useScissor = true; testOut.scissor = {16, 42, 144u, 28u};
        cpuDraw(qB2Recv, testOut);

        cpuDraw(qB3ClearC, clearC);
        cpuDraw(qB3Parent, writeP);
        cpuDraw(qB3Child, writeC);
        testIgn.useScissor = true; testIgn.scissor = {16, 76, 144u, 28u};
        cpuDraw(qB3Ign, testIgn);
        testIn.useScissor = true; testIn.scissor = {16, 76, 144u, 28u};
        cpuDraw(qB3In, testIn);

        CpuDrawState softSt{};
        softSt.softMaskRect = uboSoft.softMaskRect;
        softSt.softMaskFeather = uboSoft.softMaskFeather;
        cpuDraw(qSoft, softSt);
    }

    ScopedSceneDrain drain(dev);
    ScopedTextureHandle rtTex(dev), dsTex(dev);
    ScopedTextureViewHandle rtView(dev), dsView(dev);
    if (!gpu.CreateColorRT(kW, kH, rtTex.handle, rtView.handle) ||
        !gpu.CreateDepthStencilRT(kW, kH, dsTex.handle, dsView.handle)) {
        return false;
    }

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    bool ok = gpu.WriteMeshUbo(0u, uboNormal) && gpu.WriteMeshUbo(1u, uboSoft) &&
              dev.WriteBuffer(gpu.m_vb, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts.Data()),
                                                  verts.Size() * sizeof(render::Vertex2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_ib, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx.Data()),
                                                  idx.Size() * sizeof(uint16_t)))
                  .IsOk();
    if (ok) {
        rhi::CommandEncoder enc;
        ok = enc.Initialize(dev, alloc).IsOk();
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rtView.handle;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        colorAtt.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::RenderPassDepthStencilAttachment depthAtt{};
        depthAtt.view = dsView.handle;
        depthAtt.depthLoadOp = rhi::LoadOp::Clear;
        depthAtt.depthStoreOp = rhi::StoreOp::Discard;
        depthAtt.depthClearValue = 1.0f;
        depthAtt.stencilLoadOp = rhi::LoadOp::Clear;
        depthAtt.stencilStoreOp = rhi::StoreOp::Discard;
        depthAtt.stencilClearValue = 0u;

        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("V08_stencil_pass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        passDesc.depthStencil = &depthAtt;

        const rhi::RenderPipelineHandle pIn = breakMask ? gpu.m_pipeMeshPremulDS : gpu.m_pipeStencilTestInside;
        const rhi::RenderPipelineHandle pOut = breakMask ? gpu.m_pipeMeshPremulDS : gpu.m_pipeStencilTestOutside;
        const rhi::RenderPipelineHandle pIgn = breakMask ? gpu.m_pipeMeshPremulDS : gpu.m_pipeStencilTestIgnore;

        auto bindMeshPipe = [&](rhi::RenderPipelineHandle pipe, uint32_t uboSlot) -> bool {
            return enc.SetPipeline(pipe).IsOk() && enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() &&
                   enc.SetBindGroup(1u, gpu.m_uboBgs[uboSlot]).IsOk();
        };

        ok = ok && enc.BeginRenderPass(passDesc).IsOk() &&
             // Clear background to (0,0,0,0) (SetPipeline BEFORE SetVertexBuffer per D3D12 stride lookup!)
             bindMeshPipe(gpu.m_pipeMeshOpaqueDS, 0u) && enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
             enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, qClear, 0, 0u).IsOk() &&
             // Band 1 & 2 stencil writes
             bindMeshPipe(gpu.m_pipeStencilWriteParent, 0u) && enc.DrawIndexed(6u, 1u, qB12Parent, 0, 0u).IsOk() &&
             bindMeshPipe(gpu.m_pipeStencilWriteChild, 0u) && enc.DrawIndexed(6u, 1u, qB12M1, 0, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, qB12M2, 0, 0u).IsOk() &&
             // Band 1: scissor + VisibleInsideMask
             enc.SetScissor({16, 8, 144u, 28u}).IsOk() && bindMeshPipe(pIn, 0u) &&
             enc.DrawIndexed(6u, 1u, qB1Recv, 0, 0u).IsOk() &&
             // Band 2: scissor + VisibleOutsideMask
             enc.SetScissor({16, 42, 144u, 28u}).IsOk() && bindMeshPipe(pOut, 0u) &&
             enc.DrawIndexed(6u, 1u, qB2Recv, 0, 0u).IsOk() &&
             // Band 3: reset scissor, clear child bit, write nested parent & child bits
             enc.SetScissor({0, 0, kW, kH}).IsOk() && bindMeshPipe(gpu.m_pipeStencilClearChild, 0u) &&
             enc.DrawIndexed(6u, 1u, qB3ClearC, 0, 0u).IsOk() &&
             bindMeshPipe(gpu.m_pipeStencilWriteParent, 0u) && enc.DrawIndexed(6u, 1u, qB3Parent, 0, 0u).IsOk() &&
             bindMeshPipe(gpu.m_pipeStencilWriteChild, 0u) && enc.DrawIndexed(6u, 1u, qB3Child, 0, 0u).IsOk() &&
             // Band 3 receivers: IgnoreLocal + VisibleInside
             enc.SetScissor({16, 76, 144u, 28u}).IsOk() && bindMeshPipe(pIgn, 0u) &&
             enc.DrawIndexed(6u, 1u, qB3Ign, 0, 0u).IsOk() && bindMeshPipe(pIn, 0u) &&
             enc.DrawIndexed(6u, 1u, qB3In, 0, 0u).IsOk() &&
             // Soft-edge rect mask panel
             enc.SetScissor({0, 0, kW, kH}).IsOk() && bindMeshPipe(gpu.m_pipeMeshPremulDS, breakMask ? 0u : 1u) &&
             enc.DrawIndexed(6u, 1u, qSoft, 0, 0u).IsOk() && enc.EndRenderPass().IsOk();
        auto cb = enc.Finish();
        if (cb.IsErr()) {
            printf("FAIL scene enc.Finish err=%.*s pos=%u\n", static_cast<int>(cb.GetError().message.Size()),
                   cb.GetError().message.Data(), cb.GetError().position);
            ok = false;
        } else {
            auto sub = dev.Submit(cb.Value());
            if (sub.IsErr()) {
                printf("FAIL scene dev.Submit err=%.*s pos=%u\n", static_cast<int>(sub.GetError().message.Size()),
                       sub.GetError().message.Data(), sub.GetError().position);
                ok = false;
            } else {
                auto wi = dev.WaitIdle();
                if (wi.IsErr()) {
                    printf("FAIL scene WaitIdle err=%.*s\n", static_cast<int>(wi.GetError().message.Size()),
                           wi.GetError().message.Data());
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        printf("FAIL scene ok=false\n");
    }
    const double renderMs = ElapsedMsClamped(t0, gpu.m_ops.nowMs(gpu.m_ops.userCtx));

    char details[320]{};
    snprintf(details, sizeof(details),
             "stencil_fmt=D24S8 bands=inside/outside/nested+ignore/soft_rect exhaustion_boundary=%d break_mask=%d",
             contractOk ? 1 : 0, breakMask ? 1 : 0);
    const char* name = customName ? customName : (breakMask ? "NEG_V08_broken_mask" : "V08_nested_stencil_rect_soft_mask");
    const char* cat = customCategory ? customCategory : (breakMask ? "negative" : "normal");
    return ok && FinalizeCapture(gpu, outCap, name, cat, "V08_nested_stencil_rect_soft_mask", kW, kH, rtTex.handle,
                                 cpuRef, renderMs, contractOk, details);
}

// ===========================================================================
// Scene 5: V13 257x129 Odd RT Four-Corner + Premul Group Alpha 0.375 vs Buggy 0.4375
// ===========================================================================
inline bool RunSceneV13(ParityGpuContext& gpu, AllocatorContext alloc, bool wrongPerItemAlpha04375,
                        const char* customName, const char* customCategory, ParitySceneCapture& outCap) noexcept {
    constexpr uint32_t kW = 257u;
    constexpr uint32_t kH = 129u;
    rhi::IDevice& dev = *gpu.m_ops.device;

    // Geometry:
    //   qClear: fullscreen [0..257, 0..129] transparent (0,0,0,0)
    //   qRed:   [48..160, 24..104] premul red  (128, 0, 0, 128) [alpha 0.5]
    //   qBlue:  [96..208, 24..104] premul blue (0, 0, 128, 128) [alpha 0.5]
    //   qRedBug:[48..160, 24..104] premul red  (64, 0, 0, 64)   [buggy per-item 0.5*0.5 = 0.25]
    //   qBlueBug:[96..208, 24..104] premul blue (0, 0, 64, 64)  [buggy per-item 0.5*0.5 = 0.25 -> overlap alpha 0.4375 = 112!]
    //   qCorners: 4x 8x8 exact corners at (0,0) Red, (249,0) Green, (0,121) Blue, (249,121) Yellow
    //   qFullTex: fullscreen [0..257, 0..129] UV (0,0)-(1,1) white (samples offscreen RT A with tintScale = 0.5!)
    //   qZeroGrp: [216..244, 40..88] red (255, 128, 0, 255) rendered with tintScale = (0,0,0,0) -> MUST be (0,0,0,0)!
    Array<render::Vertex2D> verts(alloc);
    Array<uint16_t> idx(alloc);
    bool quadAllocOk = true;
    auto addQuad = [&](float x0, float y0, float x1, float y1, uint32_t col) -> uint32_t {
        const uint32_t first = static_cast<uint32_t>(idx.Size());
        if (!AppendRectQuad(verts, idx, x0, y0, x1, y1, col)) quadAllocOk = false;
        return first;
    };
    const uint32_t qClear = addQuad(0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0x00000000u);
    const uint32_t qRed = addQuad(48.0f, 24.0f, 160.0f, 104.0f, render::PackRGBA8(128u, 0u, 0u, 128u));
    const uint32_t qBlue = addQuad(96.0f, 24.0f, 208.0f, 104.0f, render::PackRGBA8(0u, 0u, 128u, 128u));
    const uint32_t qRedBug = addQuad(48.0f, 24.0f, 160.0f, 104.0f, render::PackRGBA8(64u, 0u, 0u, 64u));
    const uint32_t qBlueBug = addQuad(96.0f, 24.0f, 208.0f, 104.0f, render::PackRGBA8(0u, 0u, 64u, 64u));
    const uint32_t qCornerTL = addQuad(0.0f, 0.0f, 8.0f, 8.0f, render::PackRGBA8(255u, 0u, 0u, 255u));
    const uint32_t qCornerTR = addQuad(249.0f, 0.0f, 257.0f, 8.0f, render::PackRGBA8(0u, 255u, 0u, 255u));
    const uint32_t qCornerBL = addQuad(0.0f, 121.0f, 8.0f, 129.0f, render::PackRGBA8(0u, 0u, 255u, 255u));
    const uint32_t qCornerBR = addQuad(249.0f, 121.0f, 257.0f, 129.0f, render::PackRGBA8(255u, 255u, 0u, 255u));
    const uint32_t qFullTex = addQuad(0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0xFFFFFFFFu);
    const uint32_t qZeroGrp = addQuad(216.0f, 40.0f, 244.0f, 88.0f, render::PackRGBA8(255u, 128u, 64u, 255u));
    (void)qCornerTR; (void)qCornerBL; (void)qCornerBR;
    if (!quadAllocOk) return false;

    // CPU reference (ALWAYS renders exact isolated group alpha 0.375 -> overlap (32, 0, 64, 96)!)
    CpuTexture whiteCpu(alloc);
    CpuTexture cpuRtA(alloc);
    CpuTexture cpuRef(alloc);
    if (!whiteCpu.Allocate(1u, 1u, 255u, 255u, 255u, 255u) || !cpuRtA.Allocate(kW, kH, 0u, 0u, 0u, 0u) ||
        !cpuRef.Allocate(kW, kH, 0u, 0u, 0u, 0u)) {
        return false;
    }
    {
        CpuDrawState ds{};
        ds.blendMode = render::BlendMode2D::PremultipliedAlpha;
        // Pass 1 CPU: isolated offscreen RT A (red + blue at alpha 0.5 -> overlap (0.25, 0, 0.5, 0.75))
        RasterizeMeshCpu(cpuRtA, nullptr, whiteCpu, verts.AsSpan(), Span<const uint16_t>(idx.Data() + qRed, 6u), ds);
        RasterizeMeshCpu(cpuRtA, nullptr, whiteCpu, verts.AsSpan(), Span<const uint16_t>(idx.Data() + qBlue, 6u), ds);
        // Pass 2 CPU: 4 corners + RT A composited at parent group alpha 0.5 + zero-alpha group
        RasterizeMeshCpu(cpuRef, nullptr, whiteCpu, verts.AsSpan(), Span<const uint16_t>(idx.Data() + qCornerTL, 24u), ds);
        CpuDrawState dsHalf = ds;
        dsHalf.tintScale = Float4{0.5f, 0.5f, 0.5f, 0.5f};
        RasterizeMeshCpu(cpuRef, nullptr, cpuRtA, verts.AsSpan(), Span<const uint16_t>(idx.Data() + qFullTex, 6u), dsHalf);
        CpuDrawState dsZero = ds;
        dsZero.tintScale = Float4{0.0f, 0.0f, 0.0f, 0.0f};
        RasterizeMeshCpu(cpuRef, nullptr, whiteCpu, verts.AsSpan(), Span<const uint16_t>(idx.Data() + qZeroGrp, 6u), dsZero);
    }

    ScopedSceneDrain drain(dev);
    ScopedTextureHandle rtATex(dev), rtBTex(dev);
    ScopedTextureViewHandle rtAView(dev), rtBView(dev);
    ScopedBindGroupHandle bgRtA(dev);
    if (!gpu.CreateColorRT(kW, kH, rtATex.handle, rtAView.handle) ||
        !gpu.CreateColorRT(kW, kH, rtBTex.handle, rtBView.handle)) {
        return false;
    }
    bgRtA.handle = gpu.CreateMeshTexBindGroup(rtAView.handle);
    if (!bgRtA.handle.IsValid()) return false;

    MeshFrameUbo uboNormal = gpu.MakeMeshUbo(kW, kH, false);
    // CRITICAL WebGL2 single-flip ownership: sampling a GPU-rendered offscreen FBO texture on WebGL2 flips V once!
    MeshFrameUbo uboSampleRtA = gpu.MakeMeshUbo(kW, kH, gpu.m_ops.isWebGL2);
    uboSampleRtA.tintScale = Float4{0.5f, 0.5f, 0.5f, 0.5f};
    MeshFrameUbo uboZero = gpu.MakeMeshUbo(kW, kH, false);
    uboZero.tintScale = Float4{0.0f, 0.0f, 0.0f, 0.0f};

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    bool ok = gpu.WriteMeshUbo(0u, uboNormal) && gpu.WriteMeshUbo(1u, uboSampleRtA) && gpu.WriteMeshUbo(2u, uboZero) &&
              dev.WriteBuffer(gpu.m_vb, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts.Data()),
                                                  verts.Size() * sizeof(render::Vertex2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_ib, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx.Data()),
                                                  idx.Size() * sizeof(uint16_t)))
                  .IsOk();
    if (ok) {
        rhi::CommandEncoder enc;
        ok = enc.Initialize(dev, alloc).IsOk();
        if (!wrongPerItemAlpha04375) {
            // Pass 1: Render isolated group into offscreen 257x129 RT A
            rhi::RenderPassColorAttachment attA{};
            attA.view = rtAView.handle;
            attA.loadOp = rhi::LoadOp::Clear;
            attA.storeOp = rhi::StoreOp::Store;
            attA.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
            rhi::RenderPassDesc passA{};
            passA.label = StringView("V13_offscreen_group");
            passA.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&attA, 1u);
            ok = ok && enc.BeginRenderPass(passA).IsOk() && enc.SetPipeline(gpu.m_pipeMeshOpaque).IsOk() &&
                 enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
                 enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
                 enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
                 enc.DrawIndexed(6u, 1u, qClear, 0, 0u).IsOk() && enc.SetPipeline(gpu.m_pipeMeshPremul).IsOk() &&
                 enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
                 enc.DrawIndexed(6u, 1u, qRed, 0, 0u).IsOk() && enc.DrawIndexed(6u, 1u, qBlue, 0, 0u).IsOk() &&
                 enc.EndRenderPass().IsOk();
        }
        // Pass 2: Final 257x129 RT B (4 corners + either isolated RT A @ 0.5 OR buggy per-item 0.25+0.25 -> 0.4375!)
        rhi::RenderPassColorAttachment attB{};
        attB.view = rtBView.handle;
        attB.loadOp = rhi::LoadOp::Clear;
        attB.storeOp = rhi::StoreOp::Store;
        attB.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::RenderPassDesc passB{};
        passB.label = StringView("V13_final_257x129");
        passB.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&attB, 1u);
        ok = ok && enc.BeginRenderPass(passB).IsOk() && enc.SetPipeline(gpu.m_pipeMeshOpaque).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
             enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, qClear, 0, 0u).IsOk() && enc.SetPipeline(gpu.m_pipeMeshPremul).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.DrawIndexed(24u, 1u, qCornerTL, 0, 0u).IsOk();
        if (!wrongPerItemAlpha04375) {
            ok = ok && enc.SetBindGroup(0u, bgRtA.handle).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[1]).IsOk() &&
                 enc.DrawIndexed(6u, 1u, qFullTex, 0, 0u).IsOk();
        } else {
            ok = ok && enc.DrawIndexed(6u, 1u, qRedBug, 0, 0u).IsOk() &&
                 enc.DrawIndexed(6u, 1u, qBlueBug, 0, 0u).IsOk();
        }
        ok = ok && enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[2]).IsOk() &&
             enc.DrawIndexed(6u, 1u, qZeroGrp, 0, 0u).IsOk() && enc.EndRenderPass().IsOk();
        auto cb = enc.Finish();
        if (cb.IsErr()) {
            printf("FAIL scene enc.Finish err=%.*s pos=%u\n", static_cast<int>(cb.GetError().message.Size()),
                   cb.GetError().message.Data(), cb.GetError().position);
            ok = false;
        } else {
            auto sub = dev.Submit(cb.Value());
            if (sub.IsErr()) {
                printf("FAIL scene dev.Submit err=%.*s pos=%u\n", static_cast<int>(sub.GetError().message.Size()),
                       sub.GetError().message.Data(), sub.GetError().position);
                ok = false;
            } else {
                auto wi = dev.WaitIdle();
                if (wi.IsErr()) {
                    printf("FAIL scene WaitIdle err=%.*s\n", static_cast<int>(wi.GetError().message.Size()),
                           wi.GetError().message.Data());
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        printf("FAIL scene ok=false\n");
    }
    const double renderMs = ElapsedMsClamped(t0, gpu.m_ops.nowMs(gpu.m_ops.userCtx));

    const char* name = customName ? customName : (wrongPerItemAlpha04375 ? "NEG_V13_wrong_alpha_04375" : "V13_rt_257x129_premul_alpha");
    const char* cat = customCategory ? customCategory : (wrongPerItemAlpha04375 ? "negative" : "normal");
    bool capOk = ok && FinalizeCapture(gpu, outCap, name, cat, "V13_rt_257x129_premul_alpha", kW, kH, rtBTex.handle,
                                       cpuRef, renderMs, true, "");
    if (capOk) {
        const auto pxAt = [&](uint32_t x, uint32_t y) -> const uint8_t* {
            return outCap.gpuRgba.Data() + (static_cast<size_t>(y) * kW + x) * 4u;
        };
        const uint8_t* tl = pxAt(0u, 0u);
        const uint8_t* tr = pxAt(256u, 0u);
        const uint8_t* bl = pxAt(0u, 128u);
        const uint8_t* br = pxAt(256u, 128u);
        const uint8_t* ov = pxAt(128u, 64u);
        const uint8_t* zp = pxAt(230u, 64u);
        const bool cornersOk = (tl[0] == 255u && tl[1] == 0u && tl[2] == 0u && tl[3] == 255u) &&
                               (tr[0] == 0u && tr[1] == 255u && tr[2] == 0u && tr[3] == 255u) &&
                               (bl[0] == 0u && bl[1] == 0u && bl[2] == 255u && bl[3] == 255u) &&
                               (br[0] == 255u && br[1] == 255u && br[2] == 0u && br[3] == 255u);
        const bool zeroOk = (zp[0] == 0u && zp[1] == 0u && zp[2] == 0u && zp[3] == 0u);
        const bool alphaOk = wrongPerItemAlpha04375 ? (ov[3] >= 110u && ov[3] <= 114u) : (ov[3] >= 94u && ov[3] <= 98u);
        outCap.contractChecksOk = cornersOk && zeroOk && alphaOk;
        snprintf(outCap.details, sizeof(outCap.details),
                 "size=257x129 corners_ok=%d overlap_rgba=(%u,%u,%u,%u) zero_grp=(%u,%u,%u,%u) mode=%s",
                 cornersOk ? 1 : 0, ov[0], ov[1], ov[2], ov[3], zp[0], zp[1], zp[2], zp[3],
                 wrongPerItemAlpha04375 ? "buggy_0.4375" : "isolated_0.375");
    }
    return capOk;
}

// ===========================================================================
// Scene 6: V14 5-Point Concave Polygon (Full 256x128 & Half-Size 128x64 Boundary + Mirror + Bow-Tie Reject)
// ===========================================================================
inline bool RunSceneV14(ParityGpuContext& gpu, AllocatorContext alloc, bool halfSize,
                        ParitySceneCapture& outCap) noexcept {
    const uint32_t kW = halfSize ? 128u : 256u;
    const uint32_t kH = halfSize ? 64u : 128u;
    const float scale = halfSize ? 12.0f : 24.0f;
    const float oxL = halfSize ? 8.0f : 16.0f;
    const float oyL = halfSize ? 8.0f : 16.0f;
    const float oxR = halfSize ? 72.0f : 144.0f;
    const float oyR = halfSize ? 8.0f : 16.0f;
    rhi::IDevice& dev = *gpu.m_ops.device;

    // Exact P00 V14 5-point concave polygon: A(0,0), B(4,0), C(4,4), D(2,2), E(0,4) -> 3 triangles, area=12.0!
    using namespace nova::render::geometry;
    const Vec2 concave[5] = {
        Vec2(0.0f, 0.0f), Vec2(4.0f, 0.0f), Vec2(4.0f, 4.0f), Vec2(2.0f, 2.0f), Vec2(0.0f, 4.0f),
    };
    Vec2 mirrored[5]{};
    for (int i = 0; i < 5; ++i) mirrored[i] = Vec2(concave[i].y, concave[i].x);

    Array<Vec2> cleanL(alloc), cleanR(alloc);
    Array<uint32_t> triL(alloc), triR(alloc);
    TriangulationStats statsL{}, statsR{};
    GeometryRejectInfo reject{};
    if (GeometryTessellator2D::TriangulateSimplePolygon(alloc, Span<const Vec2>(concave, 5u), TriangulationOptions{},
                                                        cleanL, triL, &statsL, &reject)
            .IsErr() ||
        GeometryTessellator2D::TriangulateSimplePolygon(alloc, Span<const Vec2>(mirrored, 5u), TriangulationOptions{},
                                                        cleanR, triR, &statsR, &reject)
            .IsErr()) {
        return false;
    }

    // Verify self-intersecting bow-tie polygon is atomically rejected by real Painter2D!
    bool bowTieRejected = false;
    {
        const Vec2 bowtie[4] = {Vec2(0.0f, 0.0f), Vec2(4.0f, 4.0f), Vec2(4.0f, 0.0f), Vec2(0.0f, 4.0f)};
        Painter2D painter;
        MemoryGeometrySink sink;
        if (painter.Initialize(alloc).IsOk() && sink.Initialize(alloc).IsOk()) {
            GeometryRejectInfo btReject{};
            if (painter.DrawPolygon(Span<const Vec2>(bowtie, 4u), FillStyle2D{}).IsOk() &&
                painter.Submit(sink, GeometrySubmitMeta{}, GeometryBatchLimits{}, &btReject).IsErr()) {
                bowTieRejected = (btReject.kind == GeometryRejectKind::SelfIntersecting && sink.Segments().IsEmpty());
            }
        }
    }

    Array<render::Vertex2D> verts(alloc);
    Array<uint16_t> idx(alloc);
    if (!AppendRectQuad(verts, idx, 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0x00000000u)) {
        return false;
    }
    const uint32_t polyFirstIdx = static_cast<uint32_t>(idx.Size());

    const uint16_t baseL = static_cast<uint16_t>(verts.Size());
    for (size_t i = 0u; i < cleanL.Size(); ++i) {
        if (!PushGrow(verts, render::Vertex2D{oxL + cleanL[i].x * scale, oyL + cleanL[i].y * scale,
                                              render::PackRGBA8(48u, 208u, 192u, 255u), 0.5f, 0.5f})) {
            return false;
        }
    }
    for (size_t i = 0u; i < triL.Size(); ++i) {
        if (!PushGrow(idx, static_cast<uint16_t>(baseL + triL[i]))) return false;
    }

    const uint16_t baseR = static_cast<uint16_t>(verts.Size());
    for (size_t i = 0u; i < cleanR.Size(); ++i) {
        if (!PushGrow(verts, render::Vertex2D{oxR + cleanR[i].x * scale, oyR + cleanR[i].y * scale,
                                              render::PackRGBA8(232u, 128u, 48u, 255u), 0.5f, 0.5f})) {
            return false;
        }
    }
    for (size_t i = 0u; i < triR.Size(); ++i) {
        if (!PushGrow(idx, static_cast<uint16_t>(baseR + triR[i]))) return false;
    }
    const uint32_t polyIdxCount = static_cast<uint32_t>(idx.Size()) - polyFirstIdx;

    CpuTexture whiteCpu(alloc);
    CpuTexture cpuRef(alloc);
    if (!whiteCpu.Allocate(1u, 1u, 255u, 255u, 255u, 255u) || !cpuRef.Allocate(kW, kH, 0u, 0u, 0u, 0u)) return false;
    {
        CpuDrawState ds{};
        ds.blendMode = render::BlendMode2D::PremultipliedAlpha;
        RasterizeMeshCpu(cpuRef, nullptr, whiteCpu, verts.AsSpan(),
                         Span<const uint16_t>(idx.Data() + polyFirstIdx, polyIdxCount), ds);
    }

    ScopedSceneDrain drain(dev);
    ScopedTextureHandle rtTex(dev);
    ScopedTextureViewHandle rtView(dev);
    if (!gpu.CreateColorRT(kW, kH, rtTex.handle, rtView.handle)) return false;

    const double t0 = gpu.m_ops.nowMs(gpu.m_ops.userCtx);
    bool ok = gpu.WriteMeshUbo(0u, gpu.MakeMeshUbo(kW, kH, false)) &&
              dev.WriteBuffer(gpu.m_vb, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts.Data()),
                                                  verts.Size() * sizeof(render::Vertex2D)))
                  .IsOk() &&
              dev.WriteBuffer(gpu.m_ib, 0u,
                              Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx.Data()),
                                                  idx.Size() * sizeof(uint16_t)))
                  .IsOk();
    if (ok) {
        rhi::CommandEncoder enc;
        ok = enc.Initialize(dev, alloc).IsOk();
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rtView.handle;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        colorAtt.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("V14_concave_pass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        ok = ok && enc.BeginRenderPass(passDesc).IsOk() && enc.SetPipeline(gpu.m_pipeMeshOpaque).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.SetVertexBuffer(0u, gpu.m_vb, 0u).IsOk() &&
             enc.SetIndexBuffer(gpu.m_ib, rhi::IndexFormat::Uint16, 0u).IsOk() &&
             enc.DrawIndexed(6u, 1u, 0u, 0, 0u).IsOk() && enc.SetPipeline(gpu.m_pipeMeshPremul).IsOk() &&
             enc.SetBindGroup(0u, gpu.m_whiteBg).IsOk() && enc.SetBindGroup(1u, gpu.m_uboBgs[0]).IsOk() &&
             enc.DrawIndexed(polyIdxCount, 1u, polyFirstIdx, 0, 0u).IsOk() && enc.EndRenderPass().IsOk();
        auto cb = enc.Finish();
        if (cb.IsErr()) {
            printf("FAIL scene enc.Finish err=%.*s pos=%u\n", static_cast<int>(cb.GetError().message.Size()),
                   cb.GetError().message.Data(), cb.GetError().position);
            ok = false;
        } else {
            auto sub = dev.Submit(cb.Value());
            if (sub.IsErr()) {
                printf("FAIL scene dev.Submit err=%.*s pos=%u\n", static_cast<int>(sub.GetError().message.Size()),
                       sub.GetError().message.Data(), sub.GetError().position);
                ok = false;
            } else {
                auto wi = dev.WaitIdle();
                if (wi.IsErr()) {
                    printf("FAIL scene WaitIdle err=%.*s\n", static_cast<int>(wi.GetError().message.Size()),
                           wi.GetError().message.Data());
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        printf("FAIL scene ok=false\n");
    }
    const double renderMs = ElapsedMsClamped(t0, gpu.m_ops.nowMs(gpu.m_ops.userCtx));

    const char* name = halfSize ? "V14_concave_polygon_half" : "V14_concave_polygon";
    const char* cat = halfSize ? "boundary" : "normal";
    bool capOk = ok && FinalizeCapture(gpu, outCap, name, cat, name, kW, kH, rtTex.handle, cpuRef, renderMs, true, "");
    if (capOk) {
        // Verify concave notch pixel (2, 3.2) in left polygon is transparent (0,0,0,0), while lobe (2, 1.0) is filled!
        const uint32_t notchX = static_cast<uint32_t>(oxL + 2.0f * scale);
        const uint32_t notchY = static_cast<uint32_t>(oyL + 3.2f * scale);
        const uint32_t lobeX = static_cast<uint32_t>(oxL + 2.0f * scale);
        const uint32_t lobeY = static_cast<uint32_t>(oyL + 1.0f * scale);
        const uint8_t* nPx = outCap.gpuRgba.Data() + (static_cast<size_t>(notchY) * kW + notchX) * 4u;
        const uint8_t* lPx = outCap.gpuRgba.Data() + (static_cast<size_t>(lobeY) * kW + lobeX) * 4u;
        const bool notchClear = (nPx[0] == 0u && nPx[1] == 0u && nPx[2] == 0u && nPx[3] == 0u);
        const bool lobeFilled = (lPx[0] == 48u && lPx[1] == 208u && lPx[2] == 192u && lPx[3] == 255u);
        outCap.contractChecksOk = statsL.triangleCount == 3u && statsR.triangleCount == 3u &&
                                  AbsF(static_cast<float>(statsL.triangulatedArea) - 12.0f) < 1e-4f &&
                                  AbsF(static_cast<float>(statsR.triangulatedArea) - 12.0f) < 1e-4f &&
                                  bowTieRejected && notchClear && lobeFilled;
        snprintf(outCap.details, sizeof(outCap.details),
                 "tris=%u area=%.1f mirror_tris=%u bowtie_reject=%d notch_clear=%d lobe_filled=%d",
                 statsL.triangleCount, statsL.triangulatedArea, statsR.triangleCount, bowTieRejected ? 1 : 0,
                 notchClear ? 1 : 0, lobeFilled ? 1 : 0);
    }
    return capOk;
}

// ---------------------------------------------------------------------------
// Primary (10 captures) & Recovery (2 captures) Suite Drivers
// ---------------------------------------------------------------------------
inline bool RunPrimaryParityScenes(ParityGpuContext& gpu, AllocatorContext alloc,
                                   Array<ParitySceneCapture>& outCaptures) noexcept {
    auto pushAndRun = [&](auto fn) -> bool {
        if (!outCaptures.TryPushBack(ParitySceneCapture(alloc))) return false;
        return fn(outCaptures[outCaptures.Size() - 1u]);
    };
    return pushAndRun([&](ParitySceneCapture& c) { return RunSceneV02(gpu, alloc, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV05(gpu, alloc, false, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV06(gpu, alloc, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV08(gpu, alloc, false, nullptr, nullptr, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV13(gpu, alloc, false, nullptr, nullptr, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV14(gpu, alloc, false, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV14(gpu, alloc, true, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV13(gpu, alloc, true, nullptr, nullptr, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV05(gpu, alloc, true, c); }) &&
           pushAndRun([&](ParitySceneCapture& c) { return RunSceneV08(gpu, alloc, true, nullptr, nullptr, c); });
}

inline bool RunRecoveryParityScenes(ParityGpuContext& gpu, AllocatorContext alloc,
                                    Array<ParitySceneCapture>& outCaptures) noexcept {
    auto pushAndRun = [&](auto fn) -> bool {
        if (!outCaptures.TryPushBack(ParitySceneCapture(alloc))) return false;
        return fn(outCaptures[outCaptures.Size() - 1u]);
    };
    return pushAndRun([&](ParitySceneCapture& c) {
               return RunSceneV13(gpu, alloc, false, "REC_V13_after_device_recreate", "recovery", c);
           }) &&
           pushAndRun([&](ParitySceneCapture& c) {
               return RunSceneV08(gpu, alloc, false, "REC_V08_after_device_recreate", "recovery", c);
           });
}

} // namespace nova::parity
