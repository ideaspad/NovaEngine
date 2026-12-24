#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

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

    [[nodiscard]] constexpr bool IsZero() const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != 0u) {
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] constexpr bool operator==(const Digest256& other) const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != other.bytes[i]) {
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] constexpr bool operator!=(const Digest256& other) const noexcept { return !(*this == other); }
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

inline constexpr u8 kMaxVertexFormatValue = static_cast<u8>(VertexFormat::Unorm8x4);
inline constexpr u8 kColorWriteMaskAll = 0x0Fu;
inline constexpr u32 kMaxPipelineSampleCount = 8u;
inline constexpr u32 kMaxPipelineStageAliases = 2u;
inline constexpr u32 kMaxPipelineShaderInputComponents = 4u;
inline constexpr size_t kMaxPipelineProgramUniformRanges = 256u;
inline constexpr size_t kMaxPipelineProgramUniformBlocks = 256u;
inline constexpr size_t kMaxPipelineProgramCombinedSamplers = 64u;
inline constexpr size_t kMaxPipelineProgramMetalBindings = 256u;

[[nodiscard]] constexpr bool IsKnownVertexFormatEnum(VertexFormat format) noexcept {
    return static_cast<u8>(format) <= kMaxVertexFormatValue;
}

[[nodiscard]] constexpr u32 VertexFormatComponentCountConstexpr(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float32: return 1u;
        case VertexFormat::Float32x2: return 2u;
        case VertexFormat::Float32x3: return 3u;
        case VertexFormat::Float32x4: return 4u;
        case VertexFormat::Uint8x4: return 4u;
        case VertexFormat::Uint16x2: return 2u;
        case VertexFormat::Uint16x4: return 4u;
        case VertexFormat::Uint32: return 1u;
        case VertexFormat::Unorm8x4: return 4u;
    }
    return 0u;
}

[[nodiscard]] constexpr u32 VertexFormatByteSizeConstexpr(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float32: return 4u;
        case VertexFormat::Float32x2: return 8u;
        case VertexFormat::Float32x3: return 12u;
        case VertexFormat::Float32x4: return 16u;
        case VertexFormat::Uint8x4: return 4u;
        case VertexFormat::Uint16x2: return 4u;
        case VertexFormat::Uint16x4: return 8u;
        case VertexFormat::Uint32: return 4u;
        case VertexFormat::Unorm8x4: return 4u;
    }
    return 0u;
}

[[nodiscard]] constexpr bool IsVertexFormatIntegerEnum(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Uint8x4:
        case VertexFormat::Uint16x2:
        case VertexFormat::Uint16x4:
        case VertexFormat::Uint32:
            return true;
        case VertexFormat::Float32:
        case VertexFormat::Float32x2:
        case VertexFormat::Float32x3:
        case VertexFormat::Float32x4:
        case VertexFormat::Unorm8x4:
            return false;
    }
    return false;
}

[[nodiscard]] constexpr bool IsVertexFormatNormalizedEnum(VertexFormat format) noexcept {
    return format == VertexFormat::Unorm8x4;
}

[[nodiscard]] constexpr bool IsKnownBlendFactorEnum(BlendFactor factor) noexcept {
    return static_cast<u8>(factor) <= static_cast<u8>(BlendFactor::OneMinusDstAlpha);
}

[[nodiscard]] constexpr bool IsKnownBlendOpEnum(BlendOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(BlendOp::Max);
}

[[nodiscard]] constexpr bool IsKnownStencilOpEnum(StencilOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(StencilOp::DecrementWrap);
}

[[nodiscard]] constexpr bool IsKnownCompareOpEnum(CompareOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(CompareOp::Always);
}

[[nodiscard]] constexpr bool IsKnownPrimitiveTopologyEnum(PrimitiveTopology topology) noexcept {
    return static_cast<u8>(topology) <= static_cast<u8>(PrimitiveTopology::PointList);
}

[[nodiscard]] constexpr bool IsKnownCullModeEnum(CullMode mode) noexcept {
    return static_cast<u8>(mode) <= static_cast<u8>(CullMode::Back);
}

[[nodiscard]] constexpr bool IsKnownFrontFaceEnum(FrontFace face) noexcept {
    return static_cast<u8>(face) <= static_cast<u8>(FrontFace::Clockwise);
}

[[nodiscard]] constexpr bool IsKnownPipelineOutputOrientationEnum(PipelineOutputOrientation orientation) noexcept {
    return static_cast<u8>(orientation) <= static_cast<u8>(PipelineOutputOrientation::OffscreenFbo);
}

[[nodiscard]] constexpr bool IsKnownShaderScalarTypeEnum(ShaderScalarType scalar) noexcept {
    return static_cast<u8>(scalar) <= static_cast<u8>(ShaderScalarType::Uint32);
}

[[nodiscard]] constexpr bool IsValidPipelineSampleCount(u32 sampleCount) noexcept {
    return sampleCount != 0u && sampleCount <= kMaxPipelineSampleCount && (sampleCount & (sampleCount - 1u)) == 0u;
}

[[nodiscard]] constexpr u8 PipelineSampleCountBit(u32 sampleCount) noexcept {
    switch (sampleCount) {
        case 1u: return 1u << 0;
        case 2u: return 1u << 1;
        case 4u: return 1u << 2;
        case 8u: return 1u << 3;
        default: return 0u;
    }
}

[[nodiscard]] constexpr bool IsValidColorWriteMask(u8 writeMask) noexcept {
    return (writeMask & static_cast<u8>(~kColorWriteMaskAll)) == 0u;
}

[[nodiscard]] constexpr bool IsValidPipelineBlendComponent(const BlendComponent& component) noexcept {
    return IsKnownBlendFactorEnum(component.srcFactor) && IsKnownBlendFactorEnum(component.dstFactor) &&
           IsKnownBlendOpEnum(component.operation);
}

[[nodiscard]] constexpr bool IsValidPipelineStencilFace(const StencilFaceState& face) noexcept {
    return IsKnownCompareOpEnum(face.compare) && IsKnownStencilOpEnum(face.failOp) &&
           IsKnownStencilOpEnum(face.depthFailOp) && IsKnownStencilOpEnum(face.passOp);
}

[[nodiscard]] constexpr bool IsValidPipelinePrimitiveState(const PrimitiveState& primitive) noexcept {
    return IsKnownPrimitiveTopologyEnum(primitive.topology) && IsKnownCullModeEnum(primitive.cullMode) &&
           IsKnownFrontFaceEnum(primitive.frontFace);
}

[[nodiscard]] constexpr bool IsValidPipelineColorTargetBasic(const ColorTargetState& target) noexcept {
    if (!IsColorFormatEnum(target.format) || !IsValidColorWriteMask(target.writeMask)) {
        return false;
    }
    if (target.blend.enabled) {
        return IsValidPipelineBlendComponent(target.blend.color) &&
               IsValidPipelineBlendComponent(target.blend.alpha);
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidPipelineDepthStencilBasic(const DepthStencilState& depth) noexcept {
    if (!IsKnownCompareOpEnum(depth.depthCompare)) {
        return false;
    }
    if (depth.format == Format::Undefined) {
        return !depth.depthWriteEnabled && depth.depthCompare == CompareOp::Always && !depth.stencilEnabled;
    }
    if (!IsDepthFormatEnum(depth.format) && !IsStencilFormatEnum(depth.format)) {
        return false;
    }
    if (depth.stencilEnabled) {
        return IsStencilFormatEnum(depth.format) && IsValidPipelineStencilFace(depth.stencilFront) &&
               IsValidPipelineStencilFace(depth.stencilBack);
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidPipelineVertexAttributeBounds(const VertexAttribute& attr, u64 stride) noexcept {
    if (!IsKnownVertexFormatEnum(attr.format) || stride == 0u) {
        return false;
    }
    const u64 byteSize = static_cast<u64>(VertexFormatByteSizeConstexpr(attr.format));
    return attr.offset <= stride && byteSize <= stride - attr.offset;
}

[[nodiscard]] constexpr bool IsValidPipelineShaderInputDesc(const PipelineShaderInputDesc& input) noexcept {
    return (input.scalar == ShaderScalarType::Float32 || input.scalar == ShaderScalarType::Uint32) &&
           input.components >= 1u && input.components <= kMaxPipelineShaderInputComponents;
}

[[nodiscard]] constexpr bool IsValidPipelineUniformRangeDesc(const PipelineUniformRangeDesc& range) noexcept {
    return range.visibility != ShaderStage::None && range.byteSize != 0u && range.blockByteSize != 0u &&
           range.byteOffset <= range.blockByteSize && range.byteSize <= range.blockByteSize - range.byteOffset;
}

[[nodiscard]] constexpr bool IsValidPipelineProgramHeader(const PipelineProgramDesc& desc) noexcept {
    return desc.version == kPipelineProgramDescVersion1 &&
           desc.structSize == static_cast<u32>(sizeof(PipelineProgramDesc)) &&
           static_cast<u8>(desc.targetBackend) <= static_cast<u8>(BackendType::WebGPU) &&
           IsKnownPipelineOutputOrientationEnum(desc.outputOrientation);
}

// ABI / layout, wire-locked enum, and constexpr validator invariants.
static_assert(sizeof(VertexFormat) == sizeof(u8) &&
                      std::is_same_v<std::underlying_type_t<VertexFormat>, u8>,
              "VertexFormat must remain 8-bit");
static_assert(static_cast<u8>(VertexFormat::Float32) == 0u && static_cast<u8>(VertexFormat::Float32x2) == 1u &&
                      static_cast<u8>(VertexFormat::Float32x3) == 2u &&
                      static_cast<u8>(VertexFormat::Float32x4) == 3u &&
                      static_cast<u8>(VertexFormat::Uint8x4) == 4u &&
                      static_cast<u8>(VertexFormat::Uint16x2) == 5u &&
                      static_cast<u8>(VertexFormat::Uint16x4) == 6u && static_cast<u8>(VertexFormat::Uint32) == 7u &&
                      static_cast<u8>(VertexFormat::Unorm8x4) == 8u,
              "VertexFormat wire-locked enumerator values must not drift");
static_assert(sizeof(BlendFactor) == sizeof(u8) && std::is_same_v<std::underlying_type_t<BlendFactor>, u8>,
              "BlendFactor must remain 8-bit");
static_assert(static_cast<u8>(BlendFactor::Zero) == 0u && static_cast<u8>(BlendFactor::OneMinusDstAlpha) == 9u,
              "BlendFactor enum range mismatch");
static_assert(sizeof(BlendOp) == sizeof(u8) && std::is_same_v<std::underlying_type_t<BlendOp>, u8>,
              "BlendOp must remain 8-bit");
static_assert(static_cast<u8>(BlendOp::Add) == 0u && static_cast<u8>(BlendOp::Max) == 4u,
              "BlendOp enum range mismatch");
static_assert(sizeof(StencilOp) == sizeof(u8) && std::is_same_v<std::underlying_type_t<StencilOp>, u8>,
              "StencilOp must remain 8-bit");
static_assert(static_cast<u8>(StencilOp::Keep) == 0u && static_cast<u8>(StencilOp::DecrementWrap) == 7u,
              "StencilOp enum range mismatch");
static_assert(sizeof(PipelineOutputOrientation) == sizeof(u8) &&
                      std::is_same_v<std::underlying_type_t<PipelineOutputOrientation>, u8>,
              "PipelineOutputOrientation must remain 8-bit");
static_assert(static_cast<u8>(PipelineOutputOrientation::Direct) == 0u &&
                      static_cast<u8>(PipelineOutputOrientation::OffscreenFbo) == 1u,
              "PipelineOutputOrientation enum range mismatch");
static_assert(sizeof(ShaderScalarType) == sizeof(u8) &&
                      std::is_same_v<std::underlying_type_t<ShaderScalarType>, u8>,
              "ShaderScalarType must remain 8-bit");
static_assert(static_cast<u8>(ShaderScalarType::Float32) == 0u && static_cast<u8>(ShaderScalarType::Int32) == 1u &&
                      static_cast<u8>(ShaderScalarType::Uint32) == 2u,
              "ShaderScalarType enum range mismatch");

static_assert(std::is_trivially_copyable_v<VertexAttribute> && std::is_standard_layout_v<VertexAttribute>,
              "VertexAttribute must remain trivially copyable and standard layout");
static_assert(sizeof(VertexAttribute) == 24u && alignof(VertexAttribute) == 8u, "VertexAttribute ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<VertexBufferLayout> && std::is_standard_layout_v<VertexBufferLayout>,
              "VertexBufferLayout must remain trivially copyable and standard layout");
static_assert(sizeof(VertexBufferLayout) == 24u && alignof(VertexBufferLayout) == 8u,
              "VertexBufferLayout ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<VertexLayoutDesc> && std::is_standard_layout_v<VertexLayoutDesc>,
              "VertexLayoutDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<NormalizedVertexBuffer> &&
                      std::is_standard_layout_v<NormalizedVertexBuffer>,
              "NormalizedVertexBuffer must remain trivially copyable and standard layout");
static_assert(sizeof(NormalizedVertexBuffer) == 24u && alignof(NormalizedVertexBuffer) == 8u,
              "NormalizedVertexBuffer ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<NormalizedVertexAttribute> &&
                      std::is_standard_layout_v<NormalizedVertexAttribute>,
              "NormalizedVertexAttribute must remain trivially copyable and standard layout");
static_assert(sizeof(NormalizedVertexAttribute) == 32u && alignof(NormalizedVertexAttribute) == 8u,
              "NormalizedVertexAttribute ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<BlendComponent> && std::is_standard_layout_v<BlendComponent>,
              "BlendComponent must remain trivially copyable and standard layout");
static_assert(sizeof(BlendComponent) == 3u && alignof(BlendComponent) == 1u, "BlendComponent ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<BlendState> && std::is_standard_layout_v<BlendState>,
              "BlendState must remain trivially copyable and standard layout");
static_assert(sizeof(BlendState) == 7u && alignof(BlendState) == 1u, "BlendState ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<ColorTargetState> && std::is_standard_layout_v<ColorTargetState>,
              "ColorTargetState must remain trivially copyable and standard layout");
static_assert(sizeof(ColorTargetState) == 10u && alignof(ColorTargetState) == 2u,
              "ColorTargetState ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<StencilFaceState> && std::is_standard_layout_v<StencilFaceState>,
              "StencilFaceState must remain trivially copyable and standard layout");
static_assert(sizeof(StencilFaceState) == 4u && alignof(StencilFaceState) == 1u,
              "StencilFaceState ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<DepthStencilState> && std::is_standard_layout_v<DepthStencilState>,
              "DepthStencilState must remain trivially copyable and standard layout");
static_assert(sizeof(DepthStencilState) == 28u && alignof(DepthStencilState) == 4u,
              "DepthStencilState ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PrimitiveState> && std::is_standard_layout_v<PrimitiveState>,
              "PrimitiveState must remain trivially copyable and standard layout");
static_assert(sizeof(PrimitiveState) == 3u && alignof(PrimitiveState) == 1u, "PrimitiveState ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<Digest256> && std::is_standard_layout_v<Digest256>,
              "Digest256 must remain trivially copyable and standard layout");
static_assert(sizeof(Digest256) == 32u && alignof(Digest256) == 1u, "Digest256 ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineShaderInputDesc> &&
                      std::is_standard_layout_v<PipelineShaderInputDesc>,
              "PipelineShaderInputDesc must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineShaderInputDesc) == 8u && alignof(PipelineShaderInputDesc) == 4u,
              "PipelineShaderInputDesc ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineUniformRangeDesc> &&
                      std::is_standard_layout_v<PipelineUniformRangeDesc>,
              "PipelineUniformRangeDesc must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineUniformRangeDesc) == 36u && alignof(PipelineUniformRangeDesc) == 4u,
              "PipelineUniformRangeDesc ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineStageAlias> && std::is_standard_layout_v<PipelineStageAlias>,
              "PipelineStageAlias must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<PipelineUniformBlockMapping> &&
                      std::is_standard_layout_v<PipelineUniformBlockMapping>,
              "PipelineUniformBlockMapping must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<PipelineCombinedSamplerMapping> &&
                      std::is_standard_layout_v<PipelineCombinedSamplerMapping>,
              "PipelineCombinedSamplerMapping must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<PipelineMetalBinding> && std::is_standard_layout_v<PipelineMetalBinding>,
              "PipelineMetalBinding must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineMetalBinding) == 24u && alignof(PipelineMetalBinding) == 4u,
              "PipelineMetalBinding ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineProgramDesc> && std::is_standard_layout_v<PipelineProgramDesc>,
              "PipelineProgramDesc must remain trivially copyable and standard layout");
static_assert(offsetof(PipelineProgramDesc, version) == 0u && offsetof(PipelineProgramDesc, structSize) == 4u,
              "PipelineProgramDesc versioned ABI prefix mismatch");
static_assert(std::is_trivially_copyable_v<RenderPipelineDesc> && std::is_standard_layout_v<RenderPipelineDesc>,
              "RenderPipelineDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<PipelineKey128> && std::is_standard_layout_v<PipelineKey128>,
              "PipelineKey128 must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineKey128) == 16u && alignof(PipelineKey128) == 8u, "PipelineKey128 ABI layout mismatch");

static_assert(IsKnownVertexFormatEnum(VertexFormat::Float32) && IsKnownVertexFormatEnum(VertexFormat::Unorm8x4));
static_assert(!IsKnownVertexFormatEnum(static_cast<VertexFormat>(9u)));
static_assert(VertexFormatComponentCountConstexpr(VertexFormat::Float32x4) == 4u &&
              VertexFormatByteSizeConstexpr(VertexFormat::Float32x4) == 16u);
static_assert(IsVertexFormatIntegerEnum(VertexFormat::Uint32) && !IsVertexFormatIntegerEnum(VertexFormat::Unorm8x4));
static_assert(IsVertexFormatNormalizedEnum(VertexFormat::Unorm8x4) &&
              !IsVertexFormatNormalizedEnum(VertexFormat::Uint8x4));
static_assert(IsValidPipelineSampleCount(1u) && IsValidPipelineSampleCount(2u) &&
              IsValidPipelineSampleCount(4u) && IsValidPipelineSampleCount(8u));
static_assert(!IsValidPipelineSampleCount(0u) && !IsValidPipelineSampleCount(3u) &&
              !IsValidPipelineSampleCount(16u));
static_assert(PipelineSampleCountBit(1u) == 1u && PipelineSampleCountBit(8u) == 8u &&
              PipelineSampleCountBit(3u) == 0u);
static_assert(IsValidColorWriteMask(0x0Fu) && !IsValidColorWriteMask(0x10u));
static_assert(IsValidPipelinePrimitiveState(PrimitiveState{}));
static_assert(!IsValidPipelinePrimitiveState(
        PrimitiveState{static_cast<PrimitiveTopology>(4u), CullMode::Back, FrontFace::CounterClockwise}));
static_assert(IsValidPipelineColorTargetBasic(ColorTargetState{Format::RGBA8Unorm, BlendState{}, 0x0Fu}));
static_assert(!IsValidPipelineColorTargetBasic(ColorTargetState{Format::D32Float, BlendState{}, 0x0Fu}));
static_assert(IsValidPipelineDepthStencilBasic(DepthStencilState{}));
static_assert(!IsValidPipelineDepthStencilBasic(DepthStencilState{Format::Undefined, true, CompareOp::Less}));
static_assert(IsValidPipelineDepthStencilBasic(DepthStencilState{Format::D24UnormS8Uint, true, CompareOp::Less, true}));
static_assert(!IsValidPipelineDepthStencilBasic(DepthStencilState{Format::D32Float, true, CompareOp::Less, true}));
static_assert(IsValidPipelineVertexAttributeBounds(VertexAttribute{0u, 0u, VertexFormat::Float32x4, 16u}, 32u));
static_assert(!IsValidPipelineVertexAttributeBounds(VertexAttribute{0u, 0u, VertexFormat::Float32x4, 20u}, 32u));
static_assert(!IsValidPipelineVertexAttributeBounds(VertexAttribute{0u, 0u, VertexFormat::Float32, UINT64_MAX}, 32u));
static_assert(IsValidPipelineUniformRangeDesc(
        PipelineUniformRangeDesc{0u, 0u, ShaderStage::Vertex, 0u, 64u, 64u, 0u, 0u, false}));
static_assert(!IsValidPipelineUniformRangeDesc(
        PipelineUniformRangeDesc{0u, 0u, ShaderStage::Vertex, UINT32_MAX, 16u, 64u, 0u, 0u, false}));
static_assert(IsValidPipelineProgramHeader(PipelineProgramDesc{}));
static_assert(Digest256{}.IsZero() && Digest256{} == Digest256{});
static_assert(!PipelineKey128{}.IsValid() && PipelineKey128{1u, 0u}.IsValid());

} // namespace nova::rhi
