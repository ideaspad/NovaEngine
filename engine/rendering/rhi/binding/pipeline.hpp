#pragma once

#include "binding/binding.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"

namespace nova::rhi {

enum class VertexFormat : u8 {
    Float32 = 0,
    Float32x2,
    Float32x3,
    Float32x4,
    Uint8x4,
    Uint16x2,
    Uint16x4,
    Uint32,
};

[[nodiscard]] bool IsValidVertexFormat(VertexFormat format) noexcept;
[[nodiscard]] u32 VertexFormatComponentCount(VertexFormat format) noexcept;
[[nodiscard]] u32 VertexFormatByteSize(VertexFormat format) noexcept;

struct VertexAttribute {
    u32 location = 0;
    u32 bufferSlot = 0;
    VertexFormat format = VertexFormat::Float32;
    u64 offset = 0;
};

struct VertexBufferLayout {
    u32 slot = 0;
    u64 stride = 0;
    bool perInstance = false;
};

struct VertexLayoutDesc {
    Span<const VertexBufferLayout> buffers;
    Span<const VertexAttribute> attributes;
};

struct NormalizedVertexBuffer {
    u32 slot = 0;
    u64 stride = 0;
    bool perInstance = false;
};

struct NormalizedVertexAttribute {
    u32 location = 0;
    u32 bufferSlot = 0;
    VertexFormat format = VertexFormat::Float32;
    u64 offset = 0;
    u32 componentCount = 0;
    u32 byteSize = 0;
};

struct CompiledVertexLayout {
    Array<NormalizedVertexBuffer> buffers;
    Array<NormalizedVertexAttribute> attributes;
    u64 hash = 0;
};

[[nodiscard]] Result<void> CompileVertexLayout(const VertexLayoutDesc& desc, const Limits& limits,
                                               AllocatorContext allocator, CompiledVertexLayout& out,
                                               String* outDiagnostic = nullptr) noexcept;

enum class BlendFactor : u8 {
    Zero = 0,
    One,
    SrcColor,
    OneMinusSrcColor,
    SrcAlpha,
    OneMinusSrcAlpha,
    DstColor,
    OneMinusDstColor,
    DstAlpha,
    OneMinusDstAlpha,
};

enum class BlendOp : u8 {
    Add = 0,
    Subtract,
    ReverseSubtract,
    Min,
    Max,
};

struct BlendComponent {
    BlendFactor srcFactor = BlendFactor::One;
    BlendFactor dstFactor = BlendFactor::Zero;
    BlendOp operation = BlendOp::Add;
};

struct BlendState {
    bool enabled = false;
    BlendComponent color{};
    BlendComponent alpha{};
};

struct ColorTargetState {
    Format format = Format::Undefined;
    BlendState blend{};
    u8 writeMask = 0x0F;
};

struct DepthStencilState {
    Format format = Format::Undefined;
    bool depthWriteEnabled = false;
    CompareOp depthCompare = CompareOp::Always;
    bool stencilEnabled = false;
};

struct PrimitiveState {
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    CullMode cullMode = CullMode::Back;
    FrontFace frontFace = FrontFace::CounterClockwise;
};

struct RenderPipelineDesc {
    StringView label;
    PipelineLayoutHandle layout{};
    ShaderModuleHandle vertexShader{};
    ShaderModuleHandle fragmentShader{};
    VertexLayoutDesc vertexLayout{};
    PrimitiveState primitive{};
    DepthStencilState depthStencil{};
    Span<const ColorTargetState> colorTargets;
    u32 sampleCount = 1;
};

struct PipelineKey128 {
    u64 lo = 0;
    u64 hi = 0;
    [[nodiscard]] constexpr bool operator==(const PipelineKey128& other) const noexcept {
        return lo == other.lo && hi == other.hi;
    }
    [[nodiscard]] constexpr bool operator!=(const PipelineKey128& other) const noexcept { return !(*this == other); }
    [[nodiscard]] constexpr bool IsValid() const noexcept { return lo != 0 || hi != 0; }
};

[[nodiscard]] Result<void> ValidateRenderPipelineState(const RenderPipelineDesc& desc, const Limits& limits,
                                                       String* outDiagnostic = nullptr) noexcept;
[[nodiscard]] PipelineKey128 ComputePipelineKey(const RenderPipelineDesc& desc, u64 vertexLayoutHash) noexcept;

} // namespace nova::rhi
