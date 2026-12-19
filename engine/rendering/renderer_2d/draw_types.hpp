#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "binding/pipeline.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::render {

inline constexpr uint32_t kMaxTextureSlotsPerBatch = 8u;
inline constexpr uint32_t kMaxSampledTexturesPerPass = 64u;
inline constexpr uint32_t kBlendMode2DCount = 6u;
inline constexpr uint32_t kDefaultMaxMeshVerticesPerBatch = 65535u;
inline constexpr uint32_t kDefaultMaxMeshIndicesPerBatch = 65535u * 3u;
inline constexpr uint32_t kDefaultUploadChunkBytes = 2u * 1024u * 1024u;
inline constexpr int32_t kWorldCanvasDefaultOrder = 0;
inline constexpr int32_t kScreenCanvasDefaultOrder = 100;
inline constexpr int32_t kDebugOverlayDefaultOrder = 10000;

enum class ShapeType2D : uint8_t {
    Sprite = 0,
    SDFRect = 1,
    Glyph = 2,
};

enum class BlendMode2D : uint8_t {
    Alpha = 0,
    Opaque = 1,
    Additive = 2,
    PremultipliedAlpha = 3,
    Multiply = 4,
    Screen = 5,
};

[[nodiscard]] constexpr bool IsValidBlendMode2D(uint8_t mode) noexcept { return mode < kBlendMode2DCount; }

[[nodiscard]] inline const char* BlendMode2DName(BlendMode2D mode) noexcept {
    switch (mode) {
        case BlendMode2D::Alpha: return "Alpha";
        case BlendMode2D::Opaque: return "Opaque";
        case BlendMode2D::Additive: return "Additive";
        case BlendMode2D::PremultipliedAlpha: return "PremultipliedAlpha";
        case BlendMode2D::Multiply: return "Multiply";
        case BlendMode2D::Screen: return "Screen";
    }
    return "Unknown";
}

// Canonical 2D blend states for all 6 BlendMode2D modes (RFC-0012 Pillar 3, RFC-0013 §06, RFC-0016 material §5).
// Preserves premultiplied RGBA8 path (RmlUi glyphs/UI) alongside straight Alpha, Opaque, Additive, Multiply, Screen.
[[nodiscard]] constexpr rhi::BlendState MakeBlendState2D(BlendMode2D mode) noexcept {
    rhi::BlendState state{};
    switch (mode) {
        case BlendMode2D::Opaque:
            state.enabled = false;
            state.color = {rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add};
            state.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add};
            break;
        case BlendMode2D::Alpha:
            state.enabled = true;
            state.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            state.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            break;
        case BlendMode2D::PremultipliedAlpha:
            state.enabled = true;
            state.color = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            state.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            break;
        case BlendMode2D::Additive:
            state.enabled = true;
            state.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::One, rhi::BlendOp::Add};
            state.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Add};
            break;
        case BlendMode2D::Multiply:
            state.enabled = true;
            state.color = {rhi::BlendFactor::DstColor, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            state.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            break;
        case BlendMode2D::Screen:
            state.enabled = true;
            state.color = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcColor, rhi::BlendOp::Add};
            state.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
            break;
    }
    return state;
}

[[nodiscard]] constexpr rhi::ColorTargetState MakeColorTargetState2D(BlendMode2D mode,
                                                                     rhi::Format format = rhi::Format::RGBA8Unorm,
                                                                     uint8_t writeMask = 0x0Fu) noexcept {
    rhi::ColorTargetState target{};
    target.format = format;
    target.blend = MakeBlendState2D(mode);
    target.writeMask = writeMask;
    return target;
}

// Holds all 5 canonical blend pipelines (Opaque/Alpha/PremultipliedAlpha/Additive/Multiply)
// for a single 2D geometry channel (InstancedQuad48B or IndexedMesh20B).
struct BlendPipelineSet2D {
    FixedArray<rhi::RenderPipelineHandle, kBlendMode2DCount> pipelines{};

    void Set(BlendMode2D mode, rhi::RenderPipelineHandle pipeline) noexcept {
        const size_t idx = static_cast<size_t>(mode);
        if (idx < kBlendMode2DCount) {
            pipelines[idx] = pipeline;
        }
    }

    [[nodiscard]] rhi::RenderPipelineHandle Get(BlendMode2D mode) const noexcept {
        const size_t idx = static_cast<size_t>(mode);
        return idx < kBlendMode2DCount ? pipelines[idx] : rhi::RenderPipelineHandle{};
    }

    [[nodiscard]] rhi::RenderPipelineHandle ResolveOrDefault(uint8_t blendMode,
                                                             rhi::RenderPipelineHandle fallback) const noexcept {
        if (blendMode < kBlendMode2DCount && pipelines[blendMode].IsValid()) {
            return pipelines[blendMode];
        }
        return fallback;
    }

    [[nodiscard]] bool HasAll() const noexcept {
        for (size_t i = 0; i < kBlendMode2DCount; ++i) {
            if (!pipelines[i].IsValid()) {
                return false;
            }
        }
        return true;
    }
};

enum class FilterMode2D : uint8_t {
    Nearest = 0,
    Linear = 1,
};

[[nodiscard]] inline rhi::SamplerDesc MakeSamplerDesc2D(FilterMode2D filter,
                                                        rhi::AddressMode address = rhi::AddressMode::ClampToEdge,
                                                        bool enableMipmaps = false,
                                                        StringView label = StringView()) noexcept {
    rhi::SamplerDesc desc{};
    desc.label = label;
    const rhi::FilterMode rhiFilter =
        (filter == FilterMode2D::Linear) ? rhi::FilterMode::Linear : rhi::FilterMode::Nearest;
    desc.minFilter = rhiFilter;
    desc.magFilter = rhiFilter;
    desc.mipmapFilter = enableMipmaps ? rhiFilter : rhi::FilterMode::Nearest;
    desc.addressU = address;
    desc.addressV = address;
    desc.addressW = address;
    desc.maxAnisotropy = 1.0f;
    return desc;
}

enum class Draw2DKind : uint8_t {
    InstancedQuad48B = 0,
    IndexedMesh20B = 1,
    AnalyticIndexedInstanced64B = 2,
};

enum class DrawGroupMode : uint8_t {
    NormalPainterOrder = 0,
    TransparentDepthBackToFront = 1,
    ExplicitDepthOpaqueFrontToBack = 2,
    LocalYSort = 3,
};

enum class MetricStatus : uint8_t {
    Available = 0,
    Unavailable = 1,
};

template <typename T>
struct OptionalMetric {
    T value{};
    MetricStatus status = MetricStatus::Unavailable;

    [[nodiscard]] constexpr bool IsAvailable() const noexcept { return status == MetricStatus::Available; }
    [[nodiscard]] constexpr bool IsUnavailable() const noexcept { return status == MetricStatus::Unavailable; }

    [[nodiscard]] static constexpr OptionalMetric Available(T v) noexcept {
        return OptionalMetric{v, MetricStatus::Available};
    }
    [[nodiscard]] static constexpr OptionalMetric Unavailable() noexcept {
        return OptionalMetric{T{}, MetricStatus::Unavailable};
    }
};

// Channel A: 48-byte GPU instance layout (DRAW-02, docs/renderer-2d.md §2).
// Shader contract:
//   location 0: vec4  (x, y, sx, sy)         @ offset 0
//   location 1: vec2  (rotation, zDepth)     @ offset 16
//   location 2: u8x4  (colorRGBA UNORM8x4)   @ offset 24
//   location 3: uint  (packedFlags integer!) @ offset 28
//   location 4: vec4  (u0, v0, u1, v1)       @ offset 32
struct alignas(16) Instance2D {
    float x = 0.0f;
    float y = 0.0f;
    float sx = 1.0f;
    float sy = 1.0f;
    float rotation = 0.0f;
    float zDepth = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    uint32_t packedFlags = 0u;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};
static_assert(sizeof(Instance2D) == 48);
static_assert(alignof(Instance2D) == 16);
static_assert(offsetof(Instance2D, x) == 0);
static_assert(offsetof(Instance2D, y) == 4);
static_assert(offsetof(Instance2D, sx) == 8);
static_assert(offsetof(Instance2D, sy) == 12);
static_assert(offsetof(Instance2D, rotation) == 16);
static_assert(offsetof(Instance2D, zDepth) == 20);
static_assert(offsetof(Instance2D, colorRGBA) == 24);
static_assert(offsetof(Instance2D, packedFlags) == 28);
static_assert(offsetof(Instance2D, u0) == 32);
static_assert(offsetof(Instance2D, v0) == 36);
static_assert(offsetof(Instance2D, u1) == 40);
static_assert(offsetof(Instance2D, v1) == 44);

// Channel B: 20-byte indexed 2D vertex (DRAW-03, docs/renderer-2d.md §2).
// Shader contract:
//   location 0: vec2  (x, y)                 @ offset 0
//   location 1: u8x4  (colorRGBA UNORM8x4)   @ offset 8
//   location 2: vec2  (u, v)                 @ offset 12
struct Vertex2D {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(Vertex2D) == 20);
static_assert(offsetof(Vertex2D, x) == 0);
static_assert(offsetof(Vertex2D, y) == 4);
static_assert(offsetof(Vertex2D, colorRGBA) == 8);
static_assert(offsetof(Vertex2D, u) == 12);
static_assert(offsetof(Vertex2D, v) == 16);

// Channel C: 64-byte analytic particle birth stream (P11/P17, particle-analytic.md §2.1).
// Bound on vertex slot 1 (perInstance = true) alongside 20B Vertex2D geometry on slot 0.
//   location 3: vec4  (initPosX, initPosY, initVelX, initVelY) @ offset 0
//   location 4: vec4  (sizeX, sizeY, initAngle, baseAngVel)    @ offset 16
//   location 5: vec4  (lifetimeSec, zDepth, orbitRadius, orbitPhase) @ offset 32
//   location 6: uint  (birthStepLo)                            @ offset 48
//   location 7: uint  (birthSeqLo)                             @ offset 52
//   location 8: uint  (birthSeqHi)                             @ offset 56
//   location 9: uint  (colorRGBA linear packed)                @ offset 60
struct alignas(16) AnalyticBirthInstance64B {
    float initPosX = 0.0f;
    float initPosY = 0.0f;
    float initVelX = 0.0f;
    float initVelY = 0.0f;
    float sizeX = 1.0f;
    float sizeY = 1.0f;
    float initAngle = 0.0f;
    float baseAngVel = 0.0f;
    float lifetimeSec = 1.0f;
    float zDepth = 0.0f;
    float orbitRadius = 0.0f;
    float orbitPhase = 0.0f;
    uint32_t birthStepLo = 0u;
    uint32_t birthSeqLo = 0u;
    uint32_t birthSeqHi = 0u;
    uint32_t colorRGBA = 0xFFFFFFFFu;
};
static_assert(sizeof(AnalyticBirthInstance64B) == 64);
static_assert(alignof(AnalyticBirthInstance64B) == 16);
static_assert(offsetof(AnalyticBirthInstance64B, initPosX) == 0);
static_assert(offsetof(AnalyticBirthInstance64B, sizeX) == 16);
static_assert(offsetof(AnalyticBirthInstance64B, lifetimeSec) == 32);
static_assert(offsetof(AnalyticBirthInstance64B, birthStepLo) == 48);
static_assert(offsetof(AnalyticBirthInstance64B, birthSeqLo) == 52);
static_assert(offsetof(AnalyticBirthInstance64B, birthSeqHi) == 56);
static_assert(offsetof(AnalyticBirthInstance64B, colorRGBA) == 60);

// Strict uint32 packedFlags helpers (no C++ bitfields).
// Layout: [0..3: texSlot | 4..7: shapeType | 8..15: blendFlags | 16..31: cornerRadius8_8]
[[nodiscard]] constexpr uint16_t EncodeCornerRadius8_8(float radius) noexcept {
    if (!(radius > 0.0f)) {
        return 0u;
    }
    const float scaled = radius * 256.0f + 0.5f;
    if (scaled >= 65535.0f) {
        return 65535u;
    }
    return static_cast<uint16_t>(scaled);
}

[[nodiscard]] constexpr uint32_t PackInstanceFlags(uint32_t texSlot, ShapeType2D shapeType, uint8_t blendFlags,
                                                   uint16_t cornerRadius8_8 = 0u) noexcept {
    return (texSlot & 0x0Fu) | ((static_cast<uint32_t>(shapeType) & 0x0Fu) << 4u) |
           (static_cast<uint32_t>(blendFlags) << 8u) | (static_cast<uint32_t>(cornerRadius8_8) << 16u);
}

[[nodiscard]] constexpr uint32_t UnpackInstanceTexSlot(uint32_t packedFlags) noexcept { return packedFlags & 0x0Fu; }

[[nodiscard]] constexpr ShapeType2D UnpackInstanceShapeType(uint32_t packedFlags) noexcept {
    return static_cast<ShapeType2D>((packedFlags >> 4u) & 0x0Fu);
}

[[nodiscard]] constexpr uint8_t UnpackInstanceBlendFlags(uint32_t packedFlags) noexcept {
    return static_cast<uint8_t>((packedFlags >> 8u) & 0xFFu);
}

[[nodiscard]] constexpr uint16_t UnpackInstanceCornerRadius8_8(uint32_t packedFlags) noexcept {
    return static_cast<uint16_t>((packedFlags >> 16u) & 0xFFFFu);
}

// Overwrites only low 4 bits (texSlot) and preserves high 28 bits intact.
[[nodiscard]] constexpr uint32_t WithInstanceTexSlot(uint32_t packedFlags, uint32_t texSlot) noexcept {
    return (packedFlags & 0xFFFFFFF0u) | (texSlot & 0x0Fu);
}

// Memory-order RGBA8 packing: byte 0 = R, byte 1 = G, byte 2 = B, byte 3 = A.
[[nodiscard]] constexpr uint32_t PackRGBA8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) noexcept {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) | (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(a) << 24u);
}

[[nodiscard]] constexpr uint8_t UnpackColorR(uint32_t rgba) noexcept { return static_cast<uint8_t>(rgba & 0xFFu); }
[[nodiscard]] constexpr uint8_t UnpackColorG(uint32_t rgba) noexcept {
    return static_cast<uint8_t>((rgba >> 8u) & 0xFFu);
}
[[nodiscard]] constexpr uint8_t UnpackColorB(uint32_t rgba) noexcept {
    return static_cast<uint8_t>((rgba >> 16u) & 0xFFu);
}
[[nodiscard]] constexpr uint8_t UnpackColorA(uint32_t rgba) noexcept {
    return static_cast<uint8_t>((rgba >> 24u) & 0xFFu);
}

[[nodiscard]] inline uint32_t ApplyOpacityToRGBA8(uint32_t rgba, float opacity) noexcept {
    float clamped = opacity;
    if (!(clamped > 0.0f)) {
        clamped = 0.0f;
    } else if (clamped > 1.0f) {
        clamped = 1.0f;
    }
    const float scaledAlpha = static_cast<float>(UnpackColorA(rgba)) * clamped + 0.5f;
    uint32_t newAlpha = 0u;
    if (scaledAlpha >= 255.0f) {
        newAlpha = 255u;
    } else if (scaledAlpha > 0.0f) {
        newAlpha = static_cast<uint32_t>(scaledAlpha);
    }
    return (rgba & 0x00FFFFFFu) | (newAlpha << 24u);
}

// Explicit vertex layouts matching shader locations 0..4 (Instance2D) and 0..2 (Vertex2D).
struct Instance2DVertexLayoutSpec {
    FixedArray<rhi::VertexBufferLayout, 1> buffers{};
    FixedArray<rhi::VertexAttribute, 5> attributes{};

    [[nodiscard]] rhi::VertexLayoutDesc Desc() const noexcept {
        return rhi::VertexLayoutDesc{buffers.AsSpan(), attributes.AsSpan()};
    }
};

struct Vertex2DVertexLayoutSpec {
    FixedArray<rhi::VertexBufferLayout, 1> buffers{};
    FixedArray<rhi::VertexAttribute, 3> attributes{};

    [[nodiscard]] rhi::VertexLayoutDesc Desc() const noexcept {
        return rhi::VertexLayoutDesc{buffers.AsSpan(), attributes.AsSpan()};
    }
};

// 48B Instance2D on slot 0 + 4B uint32 per-instance inline/page param word on slot 1 (location 5).
struct Instance2DWithParamVertexLayoutSpec {
    FixedArray<rhi::VertexBufferLayout, 2> buffers{};
    FixedArray<rhi::VertexAttribute, 6> attributes{};

    [[nodiscard]] rhi::VertexLayoutDesc Desc() const noexcept {
        return rhi::VertexLayoutDesc{buffers.AsSpan(), attributes.AsSpan()};
    }
};

// 20B Vertex2D geometry on slot 0 (locations 0..2) + 64B AnalyticBirthInstance64B on slot 1 (locations 3..9).
struct AnalyticDualStreamVertexLayoutSpec {
    FixedArray<rhi::VertexBufferLayout, 2> buffers{};
    FixedArray<rhi::VertexAttribute, 10> attributes{};

    [[nodiscard]] rhi::VertexLayoutDesc Desc() const noexcept {
        return rhi::VertexLayoutDesc{buffers.AsSpan(), attributes.AsSpan()};
    }
};

[[nodiscard]] inline Instance2DVertexLayoutSpec MakeInstance2DVertexLayout(uint32_t bufferSlot = 0u) noexcept {
    Instance2DVertexLayoutSpec spec;
    spec.buffers[0] = rhi::VertexBufferLayout{bufferSlot, sizeof(Instance2D), true};
    spec.attributes[0] = rhi::VertexAttribute{0u, bufferSlot, rhi::VertexFormat::Float32x4, offsetof(Instance2D, x)};
    spec.attributes[1] =
        rhi::VertexAttribute{1u, bufferSlot, rhi::VertexFormat::Float32x2, offsetof(Instance2D, rotation)};
    spec.attributes[2] =
        rhi::VertexAttribute{2u, bufferSlot, rhi::VertexFormat::Uint8x4, offsetof(Instance2D, colorRGBA)};
    spec.attributes[3] =
        rhi::VertexAttribute{3u, bufferSlot, rhi::VertexFormat::Uint32, offsetof(Instance2D, packedFlags)};
    spec.attributes[4] = rhi::VertexAttribute{4u, bufferSlot, rhi::VertexFormat::Float32x4, offsetof(Instance2D, u0)};
    return spec;
}

[[nodiscard]] inline Vertex2DVertexLayoutSpec MakeVertex2DVertexLayout(uint32_t bufferSlot = 0u) noexcept {
    Vertex2DVertexLayoutSpec spec;
    spec.buffers[0] = rhi::VertexBufferLayout{bufferSlot, sizeof(Vertex2D), false};
    spec.attributes[0] = rhi::VertexAttribute{0u, bufferSlot, rhi::VertexFormat::Float32x2, offsetof(Vertex2D, x)};
    spec.attributes[1] =
        rhi::VertexAttribute{1u, bufferSlot, rhi::VertexFormat::Uint8x4, offsetof(Vertex2D, colorRGBA)};
    spec.attributes[2] = rhi::VertexAttribute{2u, bufferSlot, rhi::VertexFormat::Float32x2, offsetof(Vertex2D, u)};
    return spec;
}

[[nodiscard]] inline Instance2DWithParamVertexLayoutSpec MakeInstance2DWithParamVertexLayout(
    uint32_t instanceSlot = 0u, uint32_t paramSlot = 1u) noexcept {
    Instance2DWithParamVertexLayoutSpec spec;
    spec.buffers[0] = rhi::VertexBufferLayout{instanceSlot, sizeof(Instance2D), true};
    spec.buffers[1] = rhi::VertexBufferLayout{paramSlot, sizeof(uint32_t), true};
    spec.attributes[0] =
        rhi::VertexAttribute{0u, instanceSlot, rhi::VertexFormat::Float32x4, offsetof(Instance2D, x)};
    spec.attributes[1] =
        rhi::VertexAttribute{1u, instanceSlot, rhi::VertexFormat::Float32x2, offsetof(Instance2D, rotation)};
    spec.attributes[2] =
        rhi::VertexAttribute{2u, instanceSlot, rhi::VertexFormat::Unorm8x4, offsetof(Instance2D, colorRGBA)};
    spec.attributes[3] =
        rhi::VertexAttribute{3u, instanceSlot, rhi::VertexFormat::Uint32, offsetof(Instance2D, packedFlags)};
    spec.attributes[4] =
        rhi::VertexAttribute{4u, instanceSlot, rhi::VertexFormat::Float32x4, offsetof(Instance2D, u0)};
    spec.attributes[5] = rhi::VertexAttribute{5u, paramSlot, rhi::VertexFormat::Uint32, 0u};
    return spec;
}

[[nodiscard]] inline AnalyticDualStreamVertexLayoutSpec MakeAnalyticDualStreamVertexLayout(
    uint32_t geometrySlot = 0u, uint32_t birthSlot = 1u) noexcept {
    AnalyticDualStreamVertexLayoutSpec spec;
    spec.buffers[0] = rhi::VertexBufferLayout{geometrySlot, sizeof(Vertex2D), false};
    spec.buffers[1] = rhi::VertexBufferLayout{birthSlot, sizeof(AnalyticBirthInstance64B), true};
    spec.attributes[0] =
        rhi::VertexAttribute{0u, geometrySlot, rhi::VertexFormat::Float32x2, offsetof(Vertex2D, x)};
    spec.attributes[1] =
        rhi::VertexAttribute{1u, geometrySlot, rhi::VertexFormat::Unorm8x4, offsetof(Vertex2D, colorRGBA)};
    spec.attributes[2] =
        rhi::VertexAttribute{2u, geometrySlot, rhi::VertexFormat::Float32x2, offsetof(Vertex2D, u)};
    spec.attributes[3] = rhi::VertexAttribute{3u, birthSlot, rhi::VertexFormat::Float32x4,
                                              offsetof(AnalyticBirthInstance64B, initPosX)};
    spec.attributes[4] = rhi::VertexAttribute{4u, birthSlot, rhi::VertexFormat::Float32x4,
                                              offsetof(AnalyticBirthInstance64B, sizeX)};
    spec.attributes[5] = rhi::VertexAttribute{5u, birthSlot, rhi::VertexFormat::Float32x4,
                                              offsetof(AnalyticBirthInstance64B, lifetimeSec)};
    spec.attributes[6] = rhi::VertexAttribute{6u, birthSlot, rhi::VertexFormat::Uint32,
                                              offsetof(AnalyticBirthInstance64B, birthStepLo)};
    spec.attributes[7] = rhi::VertexAttribute{7u, birthSlot, rhi::VertexFormat::Uint32,
                                              offsetof(AnalyticBirthInstance64B, birthSeqLo)};
    spec.attributes[8] = rhi::VertexAttribute{8u, birthSlot, rhi::VertexFormat::Uint32,
                                              offsetof(AnalyticBirthInstance64B, birthSeqHi)};
    spec.attributes[9] = rhi::VertexAttribute{9u, birthSlot, rhi::VertexFormat::Uint32,
                                              offsetof(AnalyticBirthInstance64B, colorRGBA)};
    return spec;
}

[[nodiscard]] inline Result<void> ValidateInstance2DLayout(const rhi::VertexLayoutDesc& desc,
                                                           uint32_t expectedSlot = 0u) noexcept {
    const Instance2DVertexLayoutSpec expected = MakeInstance2DVertexLayout(expectedSlot);
    const rhi::VertexBufferLayout* matchedBuffer = nullptr;
    for (size_t i = 0; i < desc.buffers.Size(); ++i) {
        if (desc.buffers[i].slot == expectedSlot) {
            matchedBuffer = &desc.buffers[i];
            break;
        }
    }
    if (matchedBuffer == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("missing Instance2D vertex buffer slot"), 1});
    }
    if (matchedBuffer->stride != sizeof(Instance2D) || !matchedBuffer->perInstance) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("Instance2D stride or perInstance step mismatch"), 2});
    }
    if (desc.attributes.Size() < expected.attributes.Size()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("Instance2D missing required attributes 0..4"), 3});
    }
    for (size_t i = 0; i < expected.attributes.Size(); ++i) {
        const rhi::VertexAttribute& want = expected.attributes[i];
        bool found = false;
        for (size_t j = 0; j < desc.attributes.Size(); ++j) {
            const rhi::VertexAttribute& got = desc.attributes[j];
            if (got.location == want.location) {
                if (got.bufferSlot != want.bufferSlot || got.format != want.format || got.offset != want.offset) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                                       StringView("Instance2D attribute format or offset mismatch"),
                                                       static_cast<uint32_t>(want.location + 10u)});
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                               StringView("Instance2D attribute location missing"),
                                               static_cast<uint32_t>(want.location + 20u)});
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ValidateVertex2DLayout(const rhi::VertexLayoutDesc& desc,
                                                         uint32_t expectedSlot = 0u) noexcept {
    const Vertex2DVertexLayoutSpec expected = MakeVertex2DVertexLayout(expectedSlot);
    const rhi::VertexBufferLayout* matchedBuffer = nullptr;
    for (size_t i = 0; i < desc.buffers.Size(); ++i) {
        if (desc.buffers[i].slot == expectedSlot) {
            matchedBuffer = &desc.buffers[i];
            break;
        }
    }
    if (matchedBuffer == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("missing Vertex2D vertex buffer slot"), 1});
    }
    if (matchedBuffer->stride != sizeof(Vertex2D) || matchedBuffer->perInstance) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("Vertex2D stride or perInstance step mismatch"), 2});
    }
    if (desc.attributes.Size() < expected.attributes.Size()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("Vertex2D missing required attributes 0..2"), 3});
    }
    for (size_t i = 0; i < expected.attributes.Size(); ++i) {
        const rhi::VertexAttribute& want = expected.attributes[i];
        bool found = false;
        for (size_t j = 0; j < desc.attributes.Size(); ++j) {
            const rhi::VertexAttribute& got = desc.attributes[j];
            if (got.location == want.location) {
                if (got.bufferSlot != want.bufferSlot || got.format != want.format || got.offset != want.offset) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                                       StringView("Vertex2D attribute format or offset mismatch"),
                                                       static_cast<uint32_t>(want.location + 10u)});
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                               StringView("Vertex2D attribute location missing"),
                                               static_cast<uint32_t>(want.location + 20u)});
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ValidateInstance2DWithParamLayout(const rhi::VertexLayoutDesc& desc,
                                                                    uint32_t instanceSlot = 0u,
                                                                    uint32_t paramSlot = 1u) noexcept {
    if (instanceSlot == paramSlot) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("instanceSlot and paramSlot must be distinct"), 1});
    }
    const Instance2DWithParamVertexLayoutSpec expected =
        MakeInstance2DWithParamVertexLayout(instanceSlot, paramSlot);
    for (size_t b = 0; b < expected.buffers.Size(); ++b) {
        const rhi::VertexBufferLayout& wantBuf = expected.buffers[b];
        const rhi::VertexBufferLayout* gotBuf = nullptr;
        for (size_t i = 0; i < desc.buffers.Size(); ++i) {
            if (desc.buffers[i].slot == wantBuf.slot) {
                gotBuf = &desc.buffers[i];
                break;
            }
        }
        if (gotBuf == nullptr || gotBuf->stride != wantBuf.stride || gotBuf->perInstance != wantBuf.perInstance) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                               StringView("Instance2D+Param buffer slot/stride/step mismatch"),
                                               static_cast<uint32_t>(2u + b)});
        }
    }
    for (size_t i = 0; i < expected.attributes.Size(); ++i) {
        const rhi::VertexAttribute& want = expected.attributes[i];
        bool found = false;
        for (size_t j = 0; j < desc.attributes.Size(); ++j) {
            const rhi::VertexAttribute& got = desc.attributes[j];
            if (got.location == want.location) {
                const bool colorCompat = (want.location == 2u) &&
                                         (got.format == rhi::VertexFormat::Unorm8x4 ||
                                          got.format == rhi::VertexFormat::Uint8x4);
                if (got.bufferSlot != want.bufferSlot || got.offset != want.offset ||
                    (!colorCompat && got.format != want.format)) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                                       StringView("Instance2D+Param attribute mismatch"),
                                                       static_cast<uint32_t>(10u + want.location)});
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                               StringView("Instance2D+Param missing required attribute"),
                                               static_cast<uint32_t>(30u + want.location)});
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ValidateAnalyticDualStreamLayout(const rhi::VertexLayoutDesc& desc,
                                                                   uint32_t geometrySlot = 0u,
                                                                   uint32_t birthSlot = 1u) noexcept {
    if (geometrySlot == birthSlot) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                           StringView("geometrySlot and birthSlot must be distinct"), 1});
    }
    const AnalyticDualStreamVertexLayoutSpec expected = MakeAnalyticDualStreamVertexLayout(geometrySlot, birthSlot);
    for (size_t b = 0; b < expected.buffers.Size(); ++b) {
        const rhi::VertexBufferLayout& wantBuf = expected.buffers[b];
        const rhi::VertexBufferLayout* gotBuf = nullptr;
        for (size_t i = 0; i < desc.buffers.Size(); ++i) {
            if (desc.buffers[i].slot == wantBuf.slot) {
                gotBuf = &desc.buffers[i];
                break;
            }
        }
        if (gotBuf == nullptr || gotBuf->stride != wantBuf.stride || gotBuf->perInstance != wantBuf.perInstance) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                               StringView("Analytic dual-stream buffer slot/stride/step mismatch"),
                                               static_cast<uint32_t>(2u + b)});
        }
    }
    for (size_t i = 0; i < expected.attributes.Size(); ++i) {
        const rhi::VertexAttribute& want = expected.attributes[i];
        bool found = false;
        for (size_t j = 0; j < desc.attributes.Size(); ++j) {
            const rhi::VertexAttribute& got = desc.attributes[j];
            if (got.location == want.location) {
                // Enforce strict integer vs float format and offset check (rejects Quad loc-5 Uint32@0 conflict).
                if (got.bufferSlot != want.bufferSlot || got.format != want.format || got.offset != want.offset) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                                       StringView("Analytic dual-stream attribute format/offset mismatch"),
                                                       static_cast<uint32_t>(10u + want.location)});
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Layout"),
                                               StringView("Analytic dual-stream missing required attribute"),
                                               static_cast<uint32_t>(30u + want.location)});
        }
    }
    return Result<void>::Success();
}

// Indexed mesh payload (DRAW-03). Supports CPU vertices/indices (batched + relocated)
// as well as cached GPU buffer references.
struct Mesh2DData {
    Span<const Vertex2D> vertices{};
    Span<const uint16_t> indices16{};
    Span<const uint32_t> indices32{};
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    rhi::BufferHandle vertexBuffer{};
    rhi::BufferHandle indexBuffer{};
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    uint32_t indexOffset = 0;
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
    rhi::RenderPipelineHandle pipeline{};
    uint32_t materialBindingId = 0;
    uint8_t blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
    Mat3 transform = Mat3::Identity();
    float zDepth = 0.0f;
    bool isOpaque = false;
};

struct NinePatchData {
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
    rhi::RenderPipelineHandle pipeline{};
    uint32_t materialBindingId = 0;
    Rect2 dstRect{};
    Rect2 uvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    float borderLeft = 0.0f;
    float borderRight = 0.0f;
    float borderTop = 0.0f;
    float borderBottom = 0.0f;
    float uvBorderLeft = 0.0f;
    float uvBorderRight = 0.0f;
    float uvBorderTop = 0.0f;
    float uvBorderBottom = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    uint8_t blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
    float zDepth = 0.0f;
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0;
    bool isOpaque = false;
};

[[nodiscard]] inline bool IsFiniteFloat2D(float v) noexcept { return std::isfinite(v); }

[[nodiscard]] inline bool IsFiniteMat3(const Mat3& m) noexcept {
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (!IsFiniteFloat2D(m.m[r][c])) {
                return false;
            }
        }
    }
    return true;
}

// GPU frame-level camera UBO (std140-compatible 128B layout, 16B aligned).
// Isolates per-frame-slot / per-viewport view-projection and subframe interpolation state.
struct alignas(16) Camera2DUboData {
    // Column-major 4x4 matrix (columns 0..3 packed consecutively for GLSL/Slang std140 mat4).
    float viewProj[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    float invHalfViewportX = 0.0f;
    float invHalfViewportY = 0.0f;
    float viewportWidth = 0.0f;
    float viewportHeight = 0.0f;
    float cameraPosX = 0.0f;
    float cameraPosY = 0.0f;
    float cameraZoom = 1.0f;
    float cameraRotation = 0.0f;
    float interpolationAlpha = 1.0f;
    float flipV = 0.0f; // 1.0f for WebGL2/bottom-left convention, 0.0f for top-left
    float nearZ = -1000.0f;
    float farZ = 1000.0f;
    float safeAreaMinX = 0.0f;
    float safeAreaMinY = 0.0f;
    float safeAreaMaxX = 0.0f;
    float safeAreaMaxY = 0.0f;
};
static_assert(sizeof(Camera2DUboData) == 128);
static_assert(alignof(Camera2DUboData) == 16);

// Converts a row-major 2D affine Mat3 (x' = m[0][0]*x + m[0][1]*y + m[0][2]) into a
// std140 column-major 4x4 matrix with depth mapping [nearZ, farZ] -> [0, 1].
inline void Mat3ToColumnMajorMat4(const Mat3& m, float nearZ, float farZ, bool flipV, float out[16]) noexcept {
    const float ySign = flipV ? -1.0f : 1.0f;
    const float zSpan = (farZ != nearZ) ? (farZ - nearZ) : 1.0f;
    const float zScale = 1.0f / zSpan;
    const float zBias = -nearZ * zScale;

    // Column 0
    out[0] = m.m[0][0];
    out[1] = m.m[1][0] * ySign;
    out[2] = 0.0f;
    out[3] = 0.0f;
    // Column 1
    out[4] = m.m[0][1];
    out[5] = m.m[1][1] * ySign;
    out[6] = 0.0f;
    out[7] = 0.0f;
    // Column 2 (Z depth)
    out[8] = 0.0f;
    out[9] = 0.0f;
    out[10] = zScale;
    out[11] = 0.0f;
    // Column 3 (translation)
    out[12] = m.m[0][2];
    out[13] = m.m[1][2] * ySign;
    out[14] = zBias;
    out[15] = 1.0f;
}

[[nodiscard]] inline float InterpolateAngleShortest2D(float prevRad, float currRad, float alpha) noexcept {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    float delta = currRad - prevRad;
    while (delta > kPi) {
        delta -= kTwoPi;
    }
    while (delta < -kPi) {
        delta += kTwoPi;
    }
    return prevRad + delta * alpha;
}

[[nodiscard]] inline Result<void> InterpolateCamera2DParams(Vec2 prevPos, float prevRot, float prevZoom,
                                                            Vec2 currPos, float currRot, float currZoom,
                                                            float alpha, Vec2& outPos, float& outRot,
                                                            float& outZoom) noexcept {
    if (!IsFiniteFloat2D(prevPos.x) || !IsFiniteFloat2D(prevPos.y) || !IsFiniteFloat2D(prevRot) ||
        !IsFiniteFloat2D(prevZoom) || !(prevZoom > 0.0f) || !IsFiniteFloat2D(currPos.x) ||
        !IsFiniteFloat2D(currPos.y) || !IsFiniteFloat2D(currRot) || !IsFiniteFloat2D(currZoom) ||
        !(currZoom > 0.0f) || !IsFiniteFloat2D(alpha) || alpha < 0.0f || alpha > 1.0f) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.CameraUbo"),
                                           StringView("invalid camera interpolation parameters"), 1u});
    }
    outPos = Vec2(prevPos.x + (currPos.x - prevPos.x) * alpha, prevPos.y + (currPos.y - prevPos.y) * alpha);
    outRot = InterpolateAngleShortest2D(prevRot, currRot, alpha);
    outZoom = prevZoom + (currZoom - prevZoom) * alpha;
    return Result<void>::Success();
}

[[nodiscard]] inline Camera2DUboData BuildCamera2DUboFromMat3(const Mat3& worldToNdc, Vec2 viewportLogicalSize,
                                                              Vec2 cameraPos, float zoom, float rotation, float alpha,
                                                              bool flipV, float nearZ = -1000.0f, float farZ = 1000.0f,
                                                              Rect2 safeArea = Rect2{}) noexcept {
    Camera2DUboData ubo{};
    Mat3ToColumnMajorMat4(worldToNdc, nearZ, farZ, flipV, ubo.viewProj);
    ubo.viewportWidth = viewportLogicalSize.x;
    ubo.viewportHeight = viewportLogicalSize.y;
    ubo.invHalfViewportX = (viewportLogicalSize.x > 0.0f) ? (2.0f / viewportLogicalSize.x) : 0.0f;
    ubo.invHalfViewportY = (viewportLogicalSize.y > 0.0f) ? (2.0f / viewportLogicalSize.y) : 0.0f;
    ubo.cameraPosX = cameraPos.x;
    ubo.cameraPosY = cameraPos.y;
    ubo.cameraZoom = zoom;
    ubo.cameraRotation = rotation;
    ubo.interpolationAlpha = alpha;
    ubo.flipV = flipV ? 1.0f : 0.0f;
    ubo.nearZ = nearZ;
    ubo.farZ = farZ;
    ubo.safeAreaMinX = safeArea.position.x;
    ubo.safeAreaMinY = safeArea.position.y;
    ubo.safeAreaMaxX = safeArea.position.x + safeArea.size.x;
    ubo.safeAreaMaxY = safeArea.position.y + safeArea.size.y;
    return ubo;
}

[[nodiscard]] inline Camera2DUboData BuildScreenOrthoCameraUbo2D(float width, float height,
                                                                 bool flipV = false) noexcept {
    Mat3 screenToNdc = Mat3::Identity();
    if (width > 0.0f && height > 0.0f) {
        screenToNdc.m[0][0] = 2.0f / width;
        screenToNdc.m[0][2] = -1.0f;
        screenToNdc.m[1][1] = -2.0f / height;
        screenToNdc.m[1][2] = 1.0f;
    }
    return BuildCamera2DUboFromMat3(screenToNdc, Vec2(width, height), Vec2(width * 0.5f, height * 0.5f), 1.0f, 0.0f,
                                    1.0f, flipV, -1000.0f, 1000.0f, Rect2(Vec2(0.0f, 0.0f), Vec2(width, height)));
}

// SDF rounded rectangle helpers (CPU reference matching GPU fragment SDF formula).
[[nodiscard]] inline float ClampCornerRadius2D(float cornerRadius, float width, float height) noexcept {
    if (!(cornerRadius > 0.0f)) {
        return 0.0f;
    }
    const float halfW = AbsFloat(width) * 0.5f;
    const float halfH = AbsFloat(height) * 0.5f;
    const float maxR = halfW < halfH ? halfW : halfH;
    return cornerRadius < maxR ? cornerRadius : maxR;
}

[[nodiscard]] inline float EvaluateRoundedRectSdf2D(Vec2 localPos, Vec2 halfSize, float cornerRadius) noexcept {
    const float r = ClampCornerRadius2D(cornerRadius, halfSize.x * 2.0f, halfSize.y * 2.0f);
    const float qx = AbsFloat(localPos.x) - (halfSize.x - r);
    const float qy = AbsFloat(localPos.y) - (halfSize.y - r);
    const float ox = qx > 0.0f ? qx : 0.0f;
    const float oy = qy > 0.0f ? qy : 0.0f;
    const float outsideDist = std::sqrt(ox * ox + oy * oy);
    const float maxQ = qx > qy ? qx : qy;
    const float insideDist = maxQ < 0.0f ? maxQ : 0.0f;
    return outsideDist + insideDist - r;
}

[[nodiscard]] inline float EvaluateRoundedRectCoverage2D(Vec2 localPos, Vec2 halfSize, float cornerRadius,
                                                         float aaWidth = 1.0f) noexcept {
    const float dist = EvaluateRoundedRectSdf2D(localPos, halfSize, cornerRadius);
    if (!(aaWidth > 0.0f)) {
        return dist <= 0.0f ? 1.0f : 0.0f;
    }
    const float halfAa = aaWidth * 0.5f;
    float t = (halfAa - dist) / aaWidth;
    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] inline Result<void> ValidateMesh2DData(const Mesh2DData& mesh) noexcept {
    if (!IsFiniteMat3(mesh.transform) || !IsFiniteFloat2D(mesh.zDepth)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                           StringView("mesh transform or zDepth is non-finite"), 1});
    }
    const bool hasCpuVertices = !mesh.vertices.IsEmpty();
    const bool hasGpuBuffers = mesh.vertexBuffer.IsValid() && mesh.indexBuffer.IsValid();
    if (!hasCpuVertices && !hasGpuBuffers) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                           StringView("mesh has neither CPU vertices nor GPU buffers"), 2});
    }
    const uint32_t effectiveVertexCount =
        hasCpuVertices ? static_cast<uint32_t>(mesh.vertices.Size()) : mesh.vertexCount;
    if (effectiveVertexCount == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                           StringView("mesh vertexCount is zero"), 3});
    }
    if (mesh.indexFormat == rhi::IndexFormat::Uint16 && !mesh.indices16.IsEmpty()) {
        const uint32_t count =
            mesh.indexCount != 0u ? mesh.indexCount : static_cast<uint32_t>(mesh.indices16.Size());
        if (count == 0u || static_cast<uint64_t>(mesh.indexOffset) + count > mesh.indices16.Size()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                               StringView("uint16 index slice out of bounds"), 4});
        }
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t idx = static_cast<uint32_t>(mesh.indices16[mesh.indexOffset + i]);
            if (idx >= effectiveVertexCount) {
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                                   StringView("uint16 vertex index out of range"), i + 100u});
            }
        }
        return Result<void>::Success();
    }
    if (mesh.indexFormat == rhi::IndexFormat::Uint32 && !mesh.indices32.IsEmpty()) {
        const uint32_t count =
            mesh.indexCount != 0u ? mesh.indexCount : static_cast<uint32_t>(mesh.indices32.Size());
        if (count == 0u || static_cast<uint64_t>(mesh.indexOffset) + count > mesh.indices32.Size()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                               StringView("uint32 index slice out of bounds"), 5});
        }
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t idx = mesh.indices32[mesh.indexOffset + i];
            if (idx >= effectiveVertexCount) {
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                                   StringView("uint32 vertex index out of range"), i + 100u});
            }
        }
        return Result<void>::Success();
    }
    if (hasGpuBuffers && mesh.indexCount > 0u) {
        return Result<void>::Success();
    }
    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Mesh"),
                                       StringView("mesh index data missing or empty"), 6});
}

// Atlas tile metadata & UV calculation (DRAW-04).
// (pixelX, pixelY, pixelW, pixelH) is the packed rectangle in atlas pixels.
// If rotated90 is true, the tile is stored rotated 90 degrees clockwise in the atlas
// (so untrimmed sprite +X maps to atlas +Y and sprite +Y maps to atlas -X).
// (trimOffsetX, trimOffsetY) and (originalW, originalH) describe transparent border trimming.
struct AtlasRegion {
    uint32_t atlasWidth = 0;
    uint32_t atlasHeight = 0;
    uint32_t pixelX = 0;
    uint32_t pixelY = 0;
    uint32_t pixelW = 0;
    uint32_t pixelH = 0;
    uint32_t originalW = 0;
    uint32_t originalH = 0;
    float trimOffsetX = 0.0f;
    float trimOffsetY = 0.0f;
    bool rotated90 = false;
};

struct AtlasUVQuad {
    Vec2 uvTL{};
    Vec2 uvTR{};
    Vec2 uvBR{};
    Vec2 uvBL{};
    // Normalized sub-rectangle inside the untrimmed destination rect [0..1] x [0..1].
    Rect2 normalizedTrimRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    bool rotated90 = false;
    bool empty = false;
};

[[nodiscard]] inline Result<void> ComputeAtlasUV(const AtlasRegion& region, AtlasUVQuad& out) noexcept {
    out = AtlasUVQuad{};
    if (region.atlasWidth == 0u || region.atlasHeight == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Atlas"),
                                           StringView("atlas dimensions must be positive"), 1});
    }
    if (!IsFiniteFloat2D(region.trimOffsetX) || !IsFiniteFloat2D(region.trimOffsetY)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Atlas"),
                                           StringView("atlas trim offset is non-finite"), 2});
    }
    if (region.pixelW == 0u || region.pixelH == 0u) {
        out.empty = true;
        out.normalizedTrimRect = Rect2(Vec2(0.0f, 0.0f), Vec2(0.0f, 0.0f));
        return Result<void>::Success();
    }
    const uint64_t endX = static_cast<uint64_t>(region.pixelX) + static_cast<uint64_t>(region.pixelW);
    const uint64_t endY = static_cast<uint64_t>(region.pixelY) + static_cast<uint64_t>(region.pixelH);
    if (endX > region.atlasWidth || endY > region.atlasHeight) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Renderer2D.Atlas"),
                                           StringView("atlas region exceeds atlas bounds"), 3});
    }

    const float invW = 1.0f / static_cast<float>(region.atlasWidth);
    const float invH = 1.0f / static_cast<float>(region.atlasHeight);
    const float uMin = static_cast<float>(region.pixelX) * invW;
    const float vMin = static_cast<float>(region.pixelY) * invH;
    const float uMax = static_cast<float>(endX) * invW;
    const float vMax = static_cast<float>(endY) * invH;

    out.rotated90 = region.rotated90;
    out.empty = false;
    if (!region.rotated90) {
        out.uvTL = Vec2(uMin, vMin);
        out.uvTR = Vec2(uMax, vMin);
        out.uvBR = Vec2(uMax, vMax);
        out.uvBL = Vec2(uMin, vMax);
    } else {
        // 90 degrees clockwise in atlas:
        // Logical TL -> atlas TR (uMax, vMin)
        // Logical TR -> atlas BR (uMax, vMax)
        // Logical BR -> atlas BL (uMin, vMax)
        // Logical BL -> atlas TL (uMin, vMin)
        out.uvTL = Vec2(uMax, vMin);
        out.uvTR = Vec2(uMax, vMax);
        out.uvBR = Vec2(uMin, vMax);
        out.uvBL = Vec2(uMin, vMin);
    }

    const float logicalTrimW = static_cast<float>(region.rotated90 ? region.pixelH : region.pixelW);
    const float logicalTrimH = static_cast<float>(region.rotated90 ? region.pixelW : region.pixelH);
    const float origW = region.originalW != 0u ? static_cast<float>(region.originalW) : logicalTrimW;
    const float origH = region.originalH != 0u ? static_cast<float>(region.originalH) : logicalTrimH;
    out.normalizedTrimRect = Rect2(Vec2(region.trimOffsetX / origW, region.trimOffsetY / origH),
                                   Vec2(logicalTrimW / origW, logicalTrimH / origH));
    return Result<void>::Success();
}

// Affine decomposition check for shear detection (DRAW-02).
struct DecomposedAffine2D {
    Vec2 translation{};
    Vec2 scale{1.0f, 1.0f};
    float rotation = 0.0f;
    bool sheared = false;
};

[[nodiscard]] inline DecomposedAffine2D DecomposeAffine2D(const Mat3& m, float shearEpsilon = 1e-4f) noexcept {
    DecomposedAffine2D out;
    out.translation = Vec2(m.m[0][2], m.m[1][2]);
    const Vec2 ex(m.m[0][0], m.m[1][0]);
    const Vec2 ey(m.m[0][1], m.m[1][1]);
    const float lenX = ex.Length();
    const float lenY = ey.Length();
    if (lenX <= 1e-7f || lenY <= 1e-7f) {
        out.scale = Vec2(lenX, lenY);
        out.rotation = 0.0f;
        out.sheared = false;
        return out;
    }
    const float dot = ex.x * ey.x + ex.y * ey.y;
    const float cosAngle = dot / (lenX * lenY);
    if (AbsFloat(cosAngle) > shearEpsilon) {
        out.sheared = true;
        out.scale = Vec2(lenX, lenY);
        out.rotation = std::atan2(ex.y, ex.x);
        return out;
    }
    const float cross = ex.x * ey.y - ex.y * ey.x;
    out.sheared = false;
    out.rotation = std::atan2(ex.y, ex.x);
    out.scale = Vec2(lenX, cross < 0.0f ? -lenY : lenY);
    return out;
}

// Batch key & draw item (BATCH-01..05, docs/renderer-2d.md §4, RFC-0016 material §4.2 / order-mask §7).
struct BatchKey {
    rhi::RenderPipelineHandle pipeline{};
    uint32_t materialBindingId = 0;
    uint32_t textureBindingId = 0;
    rhi::SamplerHandle sampler{};
    uint8_t blendMode = 0;
    uint32_t clipStateId = 0;
    Draw2DKind vertexLayout = Draw2DKind::InstancedQuad48B;
    uint16_t canvasId = 0;
    uint16_t viewportId = 0;
    uint32_t paramPageId = 0;
    uint32_t paramPageGeneration = 0;
    uint32_t maskStateId = 0;
    uint32_t compositeSlotId = 0;
    uint32_t sortingGroupId = 0;
    bool usesInlineParamStream = false;

    [[nodiscard]] bool operator==(const BatchKey&) const noexcept = default;
};

struct DrawItem2D {
    BatchKey batchKey{};
    int32_t canvasOrder = 0;
    uint32_t canvasCreateOrder = 0;
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0;
    DrawGroupMode groupMode = DrawGroupMode::NormalPainterOrder;
    uint64_t stableOrder = 0;
    uint64_t entityStableId = 0;
    rhi::TextureHandle sourceTexture{};
    float zDepth = 0.0f;
    float sortY = 0.0f;
    uint32_t payloadIndex = 0;
    bool isOpaque = false;
    // Extended P11 fields (zero-defaulted for backward compatibility):
    uint32_t inlineParamWord = 0;
    uint32_t paramRowIndex = 0;
    uint32_t paramPageEpoch = 0;
    bool usesParamPage = false;
    uint32_t componentLocalOrder = 0;
    uint32_t partOrder = 0;
    uint32_t orderedSeq = 0;
    uint8_t maskInteraction = 0;
};

// Diagnostics & break reason taxonomy (BATCH-07, BATCH-09, RFC-0016 P11/P22).
enum class BatchBreakReason : uint8_t {
    None = 0,
    FirstBatch,
    CanvasOrViewport,
    GroupBoundary,
    Pipeline,
    Material,
    Sampler,
    Blend,
    Clip,
    VertexLayout,
    Texture,
    TextureSlotsFull,
    IndexCapacity,
    UploadChunk,
    ParamPage,
    StencilOrMask,
    BirthStream,
    CompositeSlot,
    SegmentBoundary,
    Count,
};

[[nodiscard]] inline const char* BatchBreakReasonName(BatchBreakReason reason) noexcept {
    switch (reason) {
        case BatchBreakReason::None: return "None";
        case BatchBreakReason::FirstBatch: return "FirstBatch";
        case BatchBreakReason::CanvasOrViewport: return "CanvasOrViewport";
        case BatchBreakReason::GroupBoundary: return "GroupBoundary";
        case BatchBreakReason::Pipeline: return "Pipeline";
        case BatchBreakReason::Material: return "Material";
        case BatchBreakReason::Sampler: return "Sampler";
        case BatchBreakReason::Blend: return "Blend";
        case BatchBreakReason::Clip: return "Clip";
        case BatchBreakReason::VertexLayout: return "VertexLayout";
        case BatchBreakReason::Texture: return "Texture";
        case BatchBreakReason::TextureSlotsFull: return "TextureSlotsFull";
        case BatchBreakReason::IndexCapacity: return "IndexCapacity";
        case BatchBreakReason::UploadChunk: return "UploadChunk";
        case BatchBreakReason::ParamPage: return "ParamPage";
        case BatchBreakReason::StencilOrMask: return "StencilOrMask";
        case BatchBreakReason::BirthStream: return "BirthStream";
        case BatchBreakReason::CompositeSlot: return "CompositeSlot";
        case BatchBreakReason::SegmentBoundary: return "SegmentBoundary";
        case BatchBreakReason::Count: return "Count";
    }
    return "Unknown";
}

[[nodiscard]] constexpr uint32_t BatchBreakBit(BatchBreakReason reason) noexcept {
    return 1u << static_cast<uint32_t>(reason);
}

struct BatchBreakRecord {
    uint32_t batchIndex = 0;
    uint32_t sortedItemIndex = 0;
    BatchBreakReason primaryReason = BatchBreakReason::None;
    uint32_t stateDiffMask = 0;
    uint32_t sortingGroupId = 0;
    uint32_t materialBindingId = 0;
    uint32_t paramPageId = 0;
    uint32_t clipStateId = 0;
    uint32_t maskStateId = 0;
};

// Optional monotonic clock hook in nanoseconds (nullptr -> MetricStatus::Unavailable).
using ClockNowNsFn = uint64_t (*)(void* userData) noexcept;

struct ClockSource {
    ClockNowNsFn nowNs = nullptr;
    void* userData = nullptr;

    [[nodiscard]] bool IsAvailable() const noexcept { return nowNs != nullptr; }
    [[nodiscard]] uint64_t NowNs() const noexcept { return nowNs != nullptr ? nowNs(userData) : 0u; }
};

struct BatchStats {
    uint32_t submittedItems = 0;
    uint32_t drawCalls = 0;
    uint32_t batchCount = 0;
    uint32_t instancedBatchCount = 0;
    uint32_t meshBatchCount = 0;
    uint32_t analyticBatchCount = 0;
    uint32_t instanceCount = 0;
    uint32_t analyticInstanceCount = 0;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    uint32_t uploadChunkCount = 0;
    uint64_t uploadBytes = 0;
    uint64_t inlineParamUploadBytes = 0;
    uint64_t paramPageUploadBytes = 0;
    uint64_t cpuCopyBytes = 0;
    uint32_t stencilOpCount = 0;
    uint32_t stencilClearCount = 0;
    uint32_t physicalPassBoundaryCount = 0;
    FixedArray<uint32_t, static_cast<size_t>(BatchBreakReason::Count)> breakHistogram{};

    OptionalMetric<uint64_t> extractTimeNs = OptionalMetric<uint64_t>::Unavailable();
    OptionalMetric<uint64_t> sortTimeNs = OptionalMetric<uint64_t>::Unavailable();
    OptionalMetric<uint64_t> batchTimeNs = OptionalMetric<uint64_t>::Unavailable();
    OptionalMetric<uint64_t> encodeUploadTimeNs = OptionalMetric<uint64_t>::Unavailable();
    OptionalMetric<uint64_t> gpuTimeNs = OptionalMetric<uint64_t>::Unavailable();
    OptionalMetric<uint64_t> vramBytes = OptionalMetric<uint64_t>::Unavailable();
    // Planning (batchTimeNs) ends before writing the packed instance and relocated mesh arrays.
    OptionalMetric<uint64_t> fillTimeNs = OptionalMetric<uint64_t>::Unavailable();

    [[nodiscard]] uint32_t BreakCount(BatchBreakReason reason) const noexcept {
        const size_t idx = static_cast<size_t>(reason);
        return idx < breakHistogram.Size() ? breakHistogram[idx] : 0u;
    }
};

struct TailFrameSample {
    uint32_t frameIndex = 0;
    uint32_t spriteCount = 0;
    uint32_t batchCount = 0;
    uint32_t chunkCount = 0;
    uint64_t uploadBytes = 0;
    uint64_t cpuCopyBytes = 0;
    OptionalMetric<uint64_t> frameTimeNs = OptionalMetric<uint64_t>::Unavailable();
    bool overloaded = false;
};

} // namespace nova::render
