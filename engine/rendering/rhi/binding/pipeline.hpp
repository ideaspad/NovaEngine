#pragma once

#include <string.h>

#include "binding/binding.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"

namespace nova::rhi {

// Existing enumerator values 0..7 are wire-locked across backends; new formats
// MUST be appended at the end.
enum class VertexFormat : u8 {
    Float32 = 0,
    Float32x2,
    Float32x3,
    Float32x4,
    Uint8x4,
    Uint16x2,
    Uint16x4,
    Uint32,
    Unorm8x4,
};

[[nodiscard]] bool IsValidVertexFormat(VertexFormat format) noexcept;
[[nodiscard]] u32 VertexFormatComponentCount(VertexFormat format) noexcept;
[[nodiscard]] u32 VertexFormatByteSize(VertexFormat format) noexcept;
[[nodiscard]] bool IsVertexFormatInteger(VertexFormat format) noexcept;
[[nodiscard]] bool IsVertexFormatNormalized(VertexFormat format) noexcept;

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
[[nodiscard]] u64 ComputeCanonicalVertexLayoutHash(const VertexLayoutDesc& desc) noexcept;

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

enum class StencilOp : u8 {
    Keep = 0,
    Zero,
    Replace,
    IncrementClamp,
    DecrementClamp,
    Invert,
    IncrementWrap,
    DecrementWrap,
};

struct StencilFaceState {
    CompareOp compare = CompareOp::Always;
    StencilOp failOp = StencilOp::Keep;
    StencilOp depthFailOp = StencilOp::Keep;
    StencilOp passOp = StencilOp::Keep;
};

struct DepthStencilState {
    Format format = Format::Undefined;
    bool depthWriteEnabled = false;
    CompareOp depthCompare = CompareOp::Always;
    bool stencilEnabled = false;
    u32 stencilReadMask = 0xFFu;
    u32 stencilWriteMask = 0xFFu;
    u32 stencilReference = 0u;
    StencilFaceState stencilFront{};
    StencilFaceState stencilBack{};
};

struct PrimitiveState {
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    CullMode cullMode = CullMode::Back;
    FrontFace frontFace = FrontFace::CounterClockwise;
};

// Versioned neutral program/binding interface descriptor appended at the tail
// of RenderPipelineDesc (RHI §5.5, RFC-0013 §06). Versioned independently of
// NVSH and pso_prewarm.json; deep-copied into RenderPipelineInfo before
// CreateRenderPipeline returns so callers never need to retain backing memory.
inline constexpr u32 kPipelineProgramDescVersion1 = 1u;

enum class PipelineOutputOrientation : u8 {
    Direct = 0,
    OffscreenFbo = 1,
};

enum class ShaderScalarType : u8 {
    Float32 = 0,
    Int32 = 1,
    Uint32 = 2,
};

struct Digest256 {
    u8 bytes[32] = {};

    [[nodiscard]] bool IsZero() const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != 0u) {
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] bool operator==(const Digest256& other) const noexcept {
        return memcmp(bytes, other.bytes, 32u) == 0;
    }
    [[nodiscard]] bool operator!=(const Digest256& other) const noexcept { return !(*this == other); }
};

struct PipelineShaderInputDesc {
    u32 location = 0;
    ShaderScalarType scalar = ShaderScalarType::Float32;
    u8 components = 1;
};

struct PipelineUniformRangeDesc {
    u32 group = 0;
    u32 binding = 0;
    ShaderStage visibility = ShaderStage::None;
    u32 byteOffset = 0;
    u32 byteSize = 0;
    u32 blockByteSize = 0;
    u32 arrayStride = 0;
    u32 matrixStride = 0;
    bool rowMajor = false;
};

struct PipelineStageAlias {
    ShaderStage stage = ShaderStage::None;
    StringView name{};
    bool mayOptimize = false;
};

struct PipelineUniformBlockMapping {
    u32 group = 0;
    u32 binding = 0;
    u32 bindingPoint = 0;
    ShaderStage visibility = ShaderStage::None;
    u32 byteSize = 0;
    FixedArray<PipelineStageAlias, 2> aliases{};
    u32 aliasCount = 0;
};

struct PipelineCombinedSamplerMapping {
    u32 imageGroup = 0;
    u32 imageBinding = 0;
    u32 samplerGroup = 0;
    u32 samplerBinding = 0;
    u32 textureUnit = 0;
    ShaderStage visibility = ShaderStage::None;
    FixedArray<PipelineStageAlias, 2> aliases{};
    u32 aliasCount = 0;
};

struct PipelineMetalBinding {
    ShaderStage stage = ShaderStage::None;
    u32 group = 0;
    u32 binding = 0;
    u32 element = 0;
    BindingType type = BindingType::UniformBuffer;
    u32 metalIndex = 0;
};

struct PipelineProgramDesc {
    u32 version = kPipelineProgramDescVersion1;
    u32 structSize = static_cast<u32>(sizeof(PipelineProgramDesc));
    BackendType targetBackend = BackendType::Auto;
    PipelineOutputOrientation outputOrientation = PipelineOutputOrientation::Direct;
    Digest256 vertexPayloadDigest{};
    Digest256 fragmentPayloadDigest{};
    Digest256 mappingDigest{};
    Span<const PipelineShaderInputDesc> inputs;
    Span<const PipelineUniformRangeDesc> uniformRanges;
    Span<const PipelineUniformBlockMapping> uniformBlocks;
    Span<const PipelineCombinedSamplerMapping> combinedSamplers;
    Span<const PipelineMetalBinding> metalBindings;
};

struct OwnedPipelineStageAlias {
    ShaderStage stage = ShaderStage::None;
    String name;
    bool mayOptimize = false;
};

struct OwnedPipelineUniformBlockMapping {
    u32 group = 0;
    u32 binding = 0;
    u32 bindingPoint = 0;
    ShaderStage visibility = ShaderStage::None;
    u32 byteSize = 0;
    FixedArray<OwnedPipelineStageAlias, 2> aliases{};
    u32 aliasCount = 0;
};

struct OwnedPipelineCombinedSamplerMapping {
    u32 imageGroup = 0;
    u32 imageBinding = 0;
    u32 samplerGroup = 0;
    u32 samplerBinding = 0;
    u32 textureUnit = 0;
    ShaderStage visibility = ShaderStage::None;
    FixedArray<OwnedPipelineStageAlias, 2> aliases{};
    u32 aliasCount = 0;
};

struct OwnedPipelineProgramDesc {
    u32 version = 0;
    BackendType targetBackend = BackendType::Auto;
    PipelineOutputOrientation outputOrientation = PipelineOutputOrientation::Direct;
    u64 contentHash = 0;
    Digest256 vertexPayloadDigest{};
    Digest256 fragmentPayloadDigest{};
    Digest256 mappingDigest{};
    Array<PipelineShaderInputDesc> inputs;
    Array<PipelineUniformRangeDesc> uniformRanges;
    Array<OwnedPipelineUniformBlockMapping> uniformBlocks;
    Array<OwnedPipelineCombinedSamplerMapping> combinedSamplers;
    Array<PipelineMetalBinding> metalBindings;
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
    // Optional versioned neutral program/binding interface description (RHI §5.5).
    // Omitting (nullptr) is allowed only for legacy layouts expressible without
    // explicit combined-sampler or orientation remaps.
    const PipelineProgramDesc* programDesc = nullptr;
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
                                                       String* outDiagnostic = nullptr,
                                                       DeviceTier tier = DeviceTier::Tier1) noexcept;
[[nodiscard]] Result<void> ValidatePipelineProgramDesc(const PipelineProgramDesc& programDesc,
                                                       const RenderPipelineDesc& pipelineDesc, const Limits& limits,
                                                       BackendType deviceBackend = BackendType::Auto,
                                                       String* outDiagnostic = nullptr) noexcept;
[[nodiscard]] Result<void> CopyPipelineProgramDesc(const PipelineProgramDesc& src, AllocatorContext allocator,
                                                   OwnedPipelineProgramDesc& out) noexcept;
[[nodiscard]] PipelineKey128 ComputePipelineKey(const RenderPipelineDesc& desc, u64 vertexLayoutHash) noexcept;
// Single canonical 128-bit pipeline key shared by DeviceBase, rhi::PipelineCache,
// and render::PipelineCache (excludes debug labels, pointers, and padding).
[[nodiscard]] PipelineKey128 ComputeCanonicalPipelineKey(const RenderPipelineDesc& desc,
                                                         u32 domainTag = 0u) noexcept;

} // namespace nova::rhi
