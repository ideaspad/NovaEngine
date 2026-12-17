#include "binding/pipeline.hpp"

#include <utility>

#include "hash/hash.hpp"

namespace nova::rhi {

namespace {

void SetPipelineDiagnostic(String* out, AllocatorContext allocator, const char* text) noexcept {
    if (out == nullptr) {
        return;
    }
    if (!out->GetAllocator().IsValid()) {
        *out = String(allocator);
    }
    (void)out->TryAssign(StringView(text));
}

[[nodiscard]] bool IsValidBlendFactor(BlendFactor factor) noexcept {
    return static_cast<u8>(factor) <= static_cast<u8>(BlendFactor::OneMinusDstAlpha);
}
[[nodiscard]] bool IsValidBlendOp(BlendOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(BlendOp::Max);
}
[[nodiscard]] bool IsValidSampleCount(u32 count) noexcept {
    return count == 1 || count == 2 || count == 4 || count == 8;
}
[[nodiscard]] u8 SampleCountBit(u32 count) noexcept {
    switch (count) {
        case 1: return 1u << 0;
        case 2: return 1u << 1;
        case 4: return 1u << 2;
        case 8: return 1u << 3;
        default: return 0;
    }
}

[[nodiscard]] bool IsValidBlendComponent(const BlendComponent& component) noexcept {
    return IsValidBlendFactor(component.srcFactor) && IsValidBlendFactor(component.dstFactor) &&
           IsValidBlendOp(component.operation);
}

} // namespace

bool IsValidVertexFormat(VertexFormat format) noexcept {
    return static_cast<u8>(format) <= static_cast<u8>(VertexFormat::Uint32);
}

u32 VertexFormatComponentCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float32: return 1;
        case VertexFormat::Float32x2: return 2;
        case VertexFormat::Float32x3: return 3;
        case VertexFormat::Float32x4: return 4;
        case VertexFormat::Uint8x4: return 4;
        case VertexFormat::Uint16x2: return 2;
        case VertexFormat::Uint16x4: return 4;
        case VertexFormat::Uint32: return 1;
    }
    return 0;
}

u32 VertexFormatByteSize(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float32: return 4;
        case VertexFormat::Float32x2: return 8;
        case VertexFormat::Float32x3: return 12;
        case VertexFormat::Float32x4: return 16;
        case VertexFormat::Uint8x4: return 4;
        case VertexFormat::Uint16x2: return 4;
        case VertexFormat::Uint16x4: return 8;
        case VertexFormat::Uint32: return 4;
    }
    return 0;
}

Result<void> CompileVertexLayout(const VertexLayoutDesc& desc, const Limits& limits, AllocatorContext allocator,
                                 CompiledVertexLayout& out, String* outDiagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.VertexLayout"), StringView("invalid allocator"), 0});
    }
    if (desc.buffers.Size() > limits.maxVertexBuffers) {
        SetPipelineDiagnostic(outDiagnostic, allocator, "vertex buffer count exceeds maxVertexBuffers");
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.VertexLayout"),
                                           StringView("too many vertex buffers"), 1});
    }
    if (desc.attributes.Size() > limits.maxVertexAttributes) {
        SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute count exceeds maxVertexAttributes");
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.VertexLayout"),
                                           StringView("too many vertex attributes"), 2});
    }
    Array<NormalizedVertexBuffer> buffers(allocator);
    if (!buffers.Reserve(desc.buffers.Size())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.VertexLayout"), StringView("buffer allocation failed"), 0});
    }
    for (size_t i = 0; i < desc.buffers.Size(); ++i) {
        const VertexBufferLayout& buffer = desc.buffers[i];
        if (buffer.slot >= limits.maxVertexBuffers || buffer.stride == 0 || buffer.stride > 4096) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "invalid vertex buffer slot or stride");
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.VertexLayout"),
                                               StringView("invalid vertex buffer slot or stride"),
                                               static_cast<u32>(i + 1)});
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.buffers[j].slot == buffer.slot) {
                SetPipelineDiagnostic(outDiagnostic, allocator, "duplicate vertex buffer slot");
                return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.VertexLayout"),
                                                   StringView("duplicate vertex buffer slot"),
                                                   static_cast<u32>(i + 1)});
            }
        }
        NormalizedVertexBuffer normalized;
        normalized.slot = buffer.slot;
        normalized.stride = buffer.stride;
        normalized.perInstance = buffer.perInstance;
        if (!buffers.TryPushBack(normalized)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.VertexLayout"),
                                               StringView("buffer push failed"), 0});
        }
    }
    Array<NormalizedVertexAttribute> attributes(allocator);
    if (!attributes.Reserve(desc.attributes.Size())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.VertexLayout"), StringView("attribute allocation failed"), 0});
    }
    for (size_t i = 0; i < desc.attributes.Size(); ++i) {
        const VertexAttribute& attribute = desc.attributes[i];
        if (!IsValidVertexFormat(attribute.format)) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "unknown vertex attribute format");
            return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.VertexLayout"),
                                               StringView("unknown vertex attribute format"),
                                               static_cast<u32>(i + 1)});
        }
        if (attribute.location >= limits.maxVertexAttributes) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute location exceeds limit");
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.VertexLayout"),
                                               StringView("vertex attribute location exceeds limit"),
                                               static_cast<u32>(i + 1)});
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.attributes[j].location == attribute.location) {
                SetPipelineDiagnostic(outDiagnostic, allocator, "duplicate vertex attribute location");
                return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.VertexLayout"),
                                                   StringView("duplicate vertex attribute location"),
                                                   static_cast<u32>(i + 1)});
            }
        }
        const NormalizedVertexBuffer* buffer = nullptr;
        for (size_t j = 0; j < buffers.Size(); ++j) {
            if (buffers.TryGet(j)->slot == attribute.bufferSlot) {
                buffer = buffers.TryGet(j);
                break;
            }
        }
        if (buffer == nullptr) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute references undeclared buffer slot");
            return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("RHI.VertexLayout"),
                                               StringView("vertex attribute buffer slot not declared"),
                                               static_cast<u32>(i + 1)});
        }
        const u32 byteSize = VertexFormatByteSize(attribute.format);
        if (attribute.offset > buffer->stride || static_cast<u64>(byteSize) > buffer->stride - attribute.offset) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute exceeds stride (out of bounds)");
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.VertexLayout"),
                                               StringView("vertex attribute out of bounds for stride"),
                                               static_cast<u32>(i + 1)});
        }
        NormalizedVertexAttribute normalized;
        normalized.location = attribute.location;
        normalized.bufferSlot = attribute.bufferSlot;
        normalized.format = attribute.format;
        normalized.offset = attribute.offset;
        normalized.componentCount = VertexFormatComponentCount(attribute.format);
        normalized.byteSize = byteSize;
        if (!attributes.TryPushBack(normalized)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.VertexLayout"),
                                               StringView("attribute push failed"), 0});
        }
    }
    // Canonical insertion sort by location/slot for deterministic hashing.
    for (size_t i = 1; i < buffers.Size(); ++i) {
        NormalizedVertexBuffer value = *buffers.TryGet(i);
        size_t pos = i;
        while (pos > 0 && buffers.TryGet(pos - 1)->slot > value.slot) {
            *buffers.TryGet(pos) = *buffers.TryGet(pos - 1);
            --pos;
        }
        *buffers.TryGet(pos) = value;
    }
    for (size_t i = 1; i < attributes.Size(); ++i) {
        NormalizedVertexAttribute value = *attributes.TryGet(i);
        size_t pos = i;
        while (pos > 0 && attributes.TryGet(pos - 1)->location > value.location) {
            *attributes.TryGet(pos) = *attributes.TryGet(pos - 1);
            --pos;
        }
        *attributes.TryGet(pos) = value;
    }
    const size_t attributeCount = desc.attributes.Size();
    u64 hash = Hash64(&attributeCount, sizeof(attributeCount), 0x564C4159u);
    for (size_t i = 0; i < buffers.Size(); ++i) {
        const NormalizedVertexBuffer* buffer = buffers.TryGet(i);
        u64 words[3] = {buffer->slot, buffer->stride, buffer->perInstance ? 1u : 0u};
        hash = Hash64(words, sizeof(words), hash);
    }
    for (size_t i = 0; i < attributes.Size(); ++i) {
        const NormalizedVertexAttribute* attribute = attributes.TryGet(i);
        u64 words[4] = {attribute->location, attribute->bufferSlot, static_cast<u64>(attribute->format),
                        attribute->offset};
        hash = Hash64(words, sizeof(words), hash);
    }
    out.buffers = std::move(buffers);
    out.attributes = std::move(attributes);
    out.hash = hash;
    return Result<void>::Success();
}

Result<void> ValidateRenderPipelineState(const RenderPipelineDesc& desc, const Limits& limits,
                                         String* outDiagnostic) noexcept {
    if (desc.layout.value == 0 || desc.vertexShader.value == 0 || desc.fragmentShader.value == 0) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "pipeline requires layout and shader handles");
        return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("RHI.Pipeline"),
                                           StringView("pipeline requires valid layout and shader handles"), 1});
    }
    if (static_cast<u8>(desc.primitive.topology) > static_cast<u8>(PrimitiveTopology::PointList) ||
        static_cast<u8>(desc.primitive.cullMode) > static_cast<u8>(CullMode::Back) ||
        static_cast<u8>(desc.primitive.frontFace) > static_cast<u8>(FrontFace::Clockwise)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                           StringView("unsupported primitive state"), 2});
    }
    if (!IsValidSampleCount(desc.sampleCount)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                           StringView("unsupported sample count"), 3});
    }
    if (desc.colorTargets.Size() > limits.maxColorAttachments) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.Pipeline"),
                                           StringView("color target count exceeds limit"), 4});
    }
    if (desc.colorTargets.IsEmpty() && desc.depthStencil.format == Format::Undefined) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Pipeline"),
                                           StringView("render pipeline has no color or depth attachment"), 5});
    }
    for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
        const ColorTargetState& target = desc.colorTargets[i];
        if (!IsKnownFormat(target.format) || !IsColorFormat(target.format)) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "color target format is not a color format");
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Pipeline"),
                                               StringView("invalid color target format"), static_cast<u32>(i + 1)});
        }
        const FormatCapabilities caps = GetFormatCapabilities(target.format, DeviceTier::Tier1);
        if (!caps.renderAttachment || (caps.msaaSampleMask & SampleCountBit(desc.sampleCount)) == 0) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "color target format cannot be rendered at sample count");
            return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                               StringView("color target format or sample count unsupported"),
                                               static_cast<u32>(i + 1)});
        }
        if ((target.writeMask & static_cast<u8>(~0x0Fu)) != 0) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Pipeline"),
                                               StringView("invalid color write mask"), static_cast<u32>(i + 1)});
        }
        if (target.blend.enabled) {
            if (!caps.blendable) {
                SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "blend enabled on non-blendable color format");
                return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                                   StringView("format is not blendable"), static_cast<u32>(i + 1)});
            }
            if (!IsValidBlendComponent(target.blend.color) || !IsValidBlendComponent(target.blend.alpha)) {
                return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                                   StringView("unsupported blend factor or operation"),
                                                   static_cast<u32>(i + 1)});
            }
        }
    }
    const DepthStencilState& depth = desc.depthStencil;
    if (static_cast<u8>(depth.depthCompare) > static_cast<u8>(CompareOp::Always)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                           StringView("unsupported depth compare operation"), 6});
    }
    if (depth.format == Format::Undefined) {
        if (depth.depthWriteEnabled || depth.depthCompare != CompareOp::Always || depth.stencilEnabled) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "depth/stencil write configured without depth attachment");
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Pipeline"),
                                               StringView("depth/stencil state requires depth attachment"), 7});
        }
    } else {
        if (!IsKnownFormat(depth.format) || (!IsDepthFormat(depth.format) && !IsStencilFormat(depth.format))) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Pipeline"),
                                               StringView("depth attachment format is not depth/stencil"), 8});
        }
        const FormatCapabilities caps = GetFormatCapabilities(depth.format, DeviceTier::Tier1);
        if (!caps.renderAttachment || (caps.msaaSampleMask & SampleCountBit(desc.sampleCount)) == 0) {
            return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Pipeline"),
                                               StringView("depth attachment format unsupported at sample count"), 9});
        }
        if (depth.stencilEnabled && !IsStencilFormat(depth.format)) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Pipeline"),
                                               StringView("stencil state requires stencil format"), 10});
        }
    }
    return Result<void>::Success();
}

PipelineKey128 ComputePipelineKey(const RenderPipelineDesc& desc, u64 vertexLayoutHash) noexcept {
    u64 lo = Hash64(&desc.layout.value, sizeof(u64), 0x50495045u);
    const u64 shaderWords[2] = {desc.vertexShader.value, desc.fragmentShader.value};
    lo = Hash64(shaderWords, sizeof(shaderWords), lo);
    lo = Hash64(&vertexLayoutHash, sizeof(vertexLayoutHash), lo);
    const u64 primitiveWords[3] = {static_cast<u64>(desc.primitive.topology) |
                                           (static_cast<u64>(desc.primitive.cullMode) << 8) |
                                           (static_cast<u64>(desc.primitive.frontFace) << 16),
                                   static_cast<u64>(desc.depthStencil.format) |
                                           (static_cast<u64>(desc.depthStencil.depthWriteEnabled ? 1u : 0u) << 16) |
                                           (static_cast<u64>(desc.depthStencil.depthCompare) << 24) |
                                           (static_cast<u64>(desc.depthStencil.stencilEnabled ? 1u : 0u) << 32),
                                   static_cast<u64>(desc.sampleCount)};
    lo = Hash64(primitiveWords, sizeof(primitiveWords), lo);
    u64 hi = Hash64(&lo, sizeof(lo), 0x50495046u);
    for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
        const ColorTargetState& target = desc.colorTargets[i];
        const u64 blendWords[8] = {
                static_cast<u64>(target.format) | (static_cast<u64>(target.writeMask) << 16) |
                        (static_cast<u64>(target.blend.enabled ? 1u : 0u) << 24),
                static_cast<u64>(target.blend.color.srcFactor) |
                        (static_cast<u64>(target.blend.color.dstFactor) << 8) |
                        (static_cast<u64>(target.blend.color.operation) << 16),
                static_cast<u64>(target.blend.alpha.srcFactor) |
                        (static_cast<u64>(target.blend.alpha.dstFactor) << 8) |
                        (static_cast<u64>(target.blend.alpha.operation) << 16),
                static_cast<u64>(i)};
        hi = Hash64(blendWords, sizeof(blendWords), hi);
    }
    if (hi == 0 && lo == 0) {
        hi = 1;
    }
    PipelineKey128 key;
    key.lo = lo;
    key.hi = hi;
    return key;
}

} // namespace nova::rhi
