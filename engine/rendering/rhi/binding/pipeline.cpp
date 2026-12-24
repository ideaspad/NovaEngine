#include "binding/pipeline.hpp"

#include <string.h>
#include <utility>

#include "device/device.hpp"
#include "hash/hash.hpp"

namespace nova::rhi {

namespace {

void SetPipelineDiagnostic(String* out, AllocatorContext allocator, const char* text) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)out;
    (void)allocator;
    (void)text;
#else
    if (out == nullptr) {
        return;
    }
    if (!out->GetAllocator().IsValid() && allocator.IsValid()) {
        *out = String(allocator);
    }
    if (out->GetAllocator().IsValid()) {
        (void)out->TryAssign(StringView(text));
    }
#endif
}

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_RHI_PIPE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_RHI_PIPE_NOINLINE __declspec(noinline)
#else
#define NOVA_RHI_PIPE_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
NOVA_RHI_PIPE_NOINLINE Result<void> ProgramFailShipping(ErrorCode code, u32 position) noexcept {
    return Result<void>::Failure(Error{code, StringView(), StringView(), position});
}
[[nodiscard]] inline Result<void> ProgramFail(ErrorCode code, const char*, u32 position = 0) noexcept {
    return ProgramFailShipping(code, position);
}
#else
[[nodiscard]] inline Result<void> ProgramFail(ErrorCode code, const char* message, u32 position = 0) noexcept {
    return Result<void>::Failure(Error{code, StringView("RHI.PipelineProgram"), StringView(message), position});
}
#endif

[[nodiscard]] bool IsValidBlendFactor(BlendFactor factor) noexcept {
    return static_cast<u8>(factor) <= static_cast<u8>(BlendFactor::OneMinusDstAlpha);
}
[[nodiscard]] bool IsValidBlendOp(BlendOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(BlendOp::Max);
}
[[nodiscard]] bool IsValidCompareOp(CompareOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(CompareOp::Always);
}
[[nodiscard]] bool IsValidStencilOp(StencilOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(StencilOp::DecrementWrap);
}
[[nodiscard]] bool IsValidStencilFace(const StencilFaceState& face) noexcept {
    return IsValidCompareOp(face.compare) && IsValidStencilOp(face.failOp) &&
           IsValidStencilOp(face.depthFailOp) && IsValidStencilOp(face.passOp);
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

[[nodiscard]] bool BlendComponentEqual(const BlendComponent& a, const BlendComponent& b) noexcept {
    return a.srcFactor == b.srcFactor && a.dstFactor == b.dstFactor && a.operation == b.operation;
}

[[nodiscard]] bool StencilFaceEqual(const StencilFaceState& a, const StencilFaceState& b) noexcept {
    return a.compare == b.compare && a.failOp == b.failOp && a.depthFailOp == b.depthFailOp &&
           a.passOp == b.passOp;
}

[[nodiscard]] bool StringViewsEqual(StringView a, StringView b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    if (a.Size() == 0) {
        return true;
    }
    if (a.Data() == nullptr || b.Data() == nullptr) {
        return false;
    }
    return memcmp(a.Data(), b.Data(), a.Size()) == 0;
}

[[nodiscard]] bool HasEmbeddedNul(StringView s) noexcept {
    if (s.Size() == 0 || s.Data() == nullptr) {
        return false;
    }
    return memchr(s.Data(), '\0', s.Size()) != nullptr;
}

[[nodiscard]] bool AliasesShareName(const PipelineStageAlias* a, u32 countA, const PipelineStageAlias* b,
                                    u32 countB) noexcept {
    for (u32 i = 0; i < countA; ++i) {
        if (a[i].name.IsEmpty()) {
            continue;
        }
        for (u32 j = 0; j < countB; ++j) {
            if (!b[j].name.IsEmpty() && StringViewsEqual(a[i].name, b[j].name)) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] bool IsSingleGraphicsStage(ShaderStage stage) noexcept {
    return stage == ShaderStage::Vertex || stage == ShaderStage::Fragment;
}

[[nodiscard]] u64 HashStringView(StringView text, u64 seed) noexcept {
    const u64 length = static_cast<u64>(text.Size());
    u64 hash = Hash64(&length, sizeof(length), seed);
    if (text.Size() != 0 && text.Data() != nullptr) {
        hash = Hash64(text.Data(), text.Size(), hash);
    }
    return hash;
}

[[nodiscard]] u64 HashStageAliases(const PipelineStageAlias* aliases, size_t maxAliases, u32 aliasCount,
                                   u64 hash) noexcept {
    const u32 safeAliases = aliasCount < maxAliases ? aliasCount : static_cast<u32>(maxAliases);
    for (u32 a = 0; a < safeAliases; ++a) {
        const PipelineStageAlias& alias = aliases[a];
        const u64 aliasWords[2] = {static_cast<u64>(alias.stage), alias.mayOptimize ? 1u : 0u};
        hash = Hash64(aliasWords, sizeof(aliasWords), hash);
        hash = HashStringView(alias.name, hash);
    }
    return hash;
}

[[nodiscard]] u64 HashProgramDesc(const PipelineProgramDesc& programDesc, u64 seed) noexcept {
    const u64 headerWords[4] = {
            static_cast<u64>(programDesc.version),
            static_cast<u64>(programDesc.targetBackend),
            static_cast<u64>(programDesc.outputOrientation),
            static_cast<u64>(programDesc.inputs.Size()) | (static_cast<u64>(programDesc.uniformRanges.Size()) << 16u) |
                    (static_cast<u64>(programDesc.uniformBlocks.Size()) << 32u) |
                    (static_cast<u64>(programDesc.combinedSamplers.Size()) << 48u),
    };
    u64 hash = Hash64(headerWords, sizeof(headerWords), seed);
    hash = Hash64(programDesc.vertexPayloadDigest.bytes, sizeof(programDesc.vertexPayloadDigest.bytes), hash);
    hash = Hash64(programDesc.fragmentPayloadDigest.bytes, sizeof(programDesc.fragmentPayloadDigest.bytes), hash);
    hash = Hash64(programDesc.mappingDigest.bytes, sizeof(programDesc.mappingDigest.bytes), hash);

    if (programDesc.inputs.Data() != nullptr) {
        for (size_t i = 0; i < programDesc.inputs.Size(); ++i) {
            const PipelineShaderInputDesc& input = programDesc.inputs[i];
            const u64 words[3] = {input.location, static_cast<u64>(input.scalar), input.components};
            hash = Hash64(words, sizeof(words), hash);
        }
    }
    if (programDesc.uniformRanges.Data() != nullptr) {
        for (size_t i = 0; i < programDesc.uniformRanges.Size(); ++i) {
            const PipelineUniformRangeDesc& range = programDesc.uniformRanges[i];
            const u64 words[9] = {
                    range.group,        range.binding,       static_cast<u64>(range.visibility),
                    range.byteOffset,   range.byteSize,      range.blockByteSize,
                    range.arrayStride,  range.matrixStride,  range.rowMajor ? 1u : 0u,
            };
            hash = Hash64(words, sizeof(words), hash);
        }
    }
    if (programDesc.uniformBlocks.Data() != nullptr) {
        for (size_t i = 0; i < programDesc.uniformBlocks.Size(); ++i) {
            const PipelineUniformBlockMapping& block = programDesc.uniformBlocks[i];
            const u64 words[6] = {block.group, block.binding, block.bindingPoint, static_cast<u64>(block.visibility),
                                  block.byteSize, block.aliasCount};
            hash = Hash64(words, sizeof(words), hash);
            hash = HashStageAliases(block.aliases.Data(), block.aliases.Size(), block.aliasCount, hash);
        }
    }
    if (programDesc.combinedSamplers.Data() != nullptr) {
        for (size_t i = 0; i < programDesc.combinedSamplers.Size(); ++i) {
            const PipelineCombinedSamplerMapping& pair = programDesc.combinedSamplers[i];
            const u64 words[7] = {pair.imageGroup,    pair.imageBinding,  pair.samplerGroup,
                                  pair.samplerBinding, pair.textureUnit,  static_cast<u64>(pair.visibility),
                                  pair.aliasCount};
            hash = Hash64(words, sizeof(words), hash);
            hash = HashStageAliases(pair.aliases.Data(), pair.aliases.Size(), pair.aliasCount, hash);
        }
    }
    const u64 metalCount = static_cast<u64>(programDesc.metalBindings.Size());
    hash = Hash64(&metalCount, sizeof(metalCount), hash);
#if !defined(__EMSCRIPTEN__)
    if (programDesc.metalBindings.Data() != nullptr) {
        for (size_t i = 0; i < programDesc.metalBindings.Size(); ++i) {
            const PipelineMetalBinding& mb = programDesc.metalBindings[i];
            const u64 words[6] = {static_cast<u64>(mb.stage), mb.group, mb.binding, mb.element, static_cast<u64>(mb.type),
                                  mb.metalIndex};
            hash = Hash64(words, sizeof(words), hash);
        }
    }
#endif
    return hash;
}

[[nodiscard]] bool ProgramDescMatchesOwned(const PipelineProgramDesc& desc,
                                           const OwnedPipelineProgramDesc& owned) noexcept {
    if (desc.structSize != static_cast<u32>(sizeof(PipelineProgramDesc))) {
        return false;
    }
    if ((desc.inputs.Size() != 0 && desc.inputs.Data() == nullptr) ||
        (desc.uniformRanges.Size() != 0 && desc.uniformRanges.Data() == nullptr) ||
        (desc.uniformBlocks.Size() != 0 && desc.uniformBlocks.Data() == nullptr) ||
        (desc.combinedSamplers.Size() != 0 && desc.combinedSamplers.Data() == nullptr) ||
        (desc.metalBindings.Size() != 0 && desc.metalBindings.Data() == nullptr)) {
        return false;
    }
    if (desc.version != owned.version || desc.targetBackend != owned.targetBackend ||
        desc.outputOrientation != owned.outputOrientation ||
        desc.vertexPayloadDigest != owned.vertexPayloadDigest ||
        desc.fragmentPayloadDigest != owned.fragmentPayloadDigest ||
        desc.mappingDigest != owned.mappingDigest ||
        desc.inputs.Size() != owned.inputs.Size() ||
        desc.uniformRanges.Size() != owned.uniformRanges.Size() ||
        desc.uniformBlocks.Size() != owned.uniformBlocks.Size() ||
        desc.combinedSamplers.Size() != owned.combinedSamplers.Size() ||
        desc.metalBindings.Size() != owned.metalBindings.Size()) {
        return false;
    }
    for (size_t i = 0; i < desc.inputs.Size(); ++i) {
        const PipelineShaderInputDesc& a = desc.inputs[i];
        const PipelineShaderInputDesc& b = *owned.inputs.TryGet(i);
        if (a.location != b.location || a.scalar != b.scalar || a.components != b.components) {
            return false;
        }
    }
    for (size_t i = 0; i < desc.uniformRanges.Size(); ++i) {
        const PipelineUniformRangeDesc& a = desc.uniformRanges[i];
        const PipelineUniformRangeDesc& b = *owned.uniformRanges.TryGet(i);
        if (a.group != b.group || a.binding != b.binding || a.visibility != b.visibility ||
            a.byteOffset != b.byteOffset || a.byteSize != b.byteSize || a.blockByteSize != b.blockByteSize ||
            a.arrayStride != b.arrayStride || a.matrixStride != b.matrixStride || a.rowMajor != b.rowMajor) {
            return false;
        }
    }
    for (size_t i = 0; i < desc.uniformBlocks.Size(); ++i) {
        const PipelineUniformBlockMapping& a = desc.uniformBlocks[i];
        const OwnedPipelineUniformBlockMapping& b = *owned.uniformBlocks.TryGet(i);
        if (a.group != b.group || a.binding != b.binding || a.bindingPoint != b.bindingPoint ||
            a.visibility != b.visibility || a.byteSize != b.byteSize || a.aliasCount != b.aliasCount) {
            return false;
        }
        for (u32 k = 0; k < a.aliasCount && k < a.aliases.Size(); ++k) {
            if (a.aliases[k].stage != b.aliases[k].stage || a.aliases[k].mayOptimize != b.aliases[k].mayOptimize ||
                !StringViewsEqual(a.aliases[k].name, b.aliases[k].name.View())) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < desc.combinedSamplers.Size(); ++i) {
        const PipelineCombinedSamplerMapping& a = desc.combinedSamplers[i];
        const OwnedPipelineCombinedSamplerMapping& b = *owned.combinedSamplers.TryGet(i);
        if (a.imageGroup != b.imageGroup || a.imageBinding != b.imageBinding ||
            a.samplerGroup != b.samplerGroup || a.samplerBinding != b.samplerBinding ||
            a.textureUnit != b.textureUnit || a.visibility != b.visibility || a.aliasCount != b.aliasCount) {
            return false;
        }
        for (u32 k = 0; k < a.aliasCount && k < a.aliases.Size(); ++k) {
            if (a.aliases[k].stage != b.aliases[k].stage || a.aliases[k].mayOptimize != b.aliases[k].mayOptimize ||
                !StringViewsEqual(a.aliases[k].name, b.aliases[k].name.View())) {
                return false;
            }
        }
    }
#if !defined(__EMSCRIPTEN__)
    for (size_t i = 0; i < desc.metalBindings.Size(); ++i) {
        const PipelineMetalBinding& a = desc.metalBindings[i];
        const PipelineMetalBinding& b = *owned.metalBindings.TryGet(i);
        if (a.stage != b.stage || a.group != b.group || a.binding != b.binding || a.element != b.element ||
            a.type != b.type || a.metalIndex != b.metalIndex) {
            return false;
        }
    }
#endif
    return true;
}

} // namespace

bool IsValidVertexFormat(VertexFormat format) noexcept {
    return static_cast<u8>(format) <= static_cast<u8>(VertexFormat::Unorm8x4);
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
        case VertexFormat::Unorm8x4: return 4;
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
        case VertexFormat::Unorm8x4: return 4;
    }
    return 0;
}

bool IsVertexFormatInteger(VertexFormat format) noexcept {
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

bool IsVertexFormatNormalized(VertexFormat format) noexcept {
    return format == VertexFormat::Unorm8x4;
}

u64 ComputeCanonicalVertexLayoutHash(const VertexLayoutDesc& desc) noexcept {
    const size_t attributeCount = desc.attributes.Data() != nullptr ? desc.attributes.Size() : 0u;
    u64 hash = Hash64(&attributeCount, sizeof(attributeCount), 0x564C4159u);

    // Zero-allocation canonical ordering by buffer slot, matching CompileVertexLayout.
    const size_t bufCount = desc.buffers.Data() != nullptr ? desc.buffers.Size() : 0u;
    u64 lastSlot = 0;
    bool hasLastSlot = false;
    size_t emittedBufs = 0;
    while (emittedBufs < bufCount) {
        bool found = false;
        u32 minSlot = 0;
        for (size_t i = 0; i < bufCount; ++i) {
            const u32 slot = desc.buffers[i].slot;
            if (hasLastSlot && static_cast<u64>(slot) <= lastSlot) {
                continue;
            }
            if (!found || slot < minSlot) {
                found = true;
                minSlot = slot;
            }
        }
        if (!found) {
            break;
        }
        for (size_t i = 0; i < bufCount; ++i) {
            if (desc.buffers[i].slot == minSlot) {
                const VertexBufferLayout& b = desc.buffers[i];
                const u64 words[3] = {b.slot, b.stride, b.perInstance ? 1u : 0u};
                hash = Hash64(words, sizeof(words), hash);
                ++emittedBufs;
            }
        }
        lastSlot = minSlot;
        hasLastSlot = true;
    }

    // Zero-allocation canonical ordering by attribute location, matching CompileVertexLayout.
    u64 lastLoc = 0;
    bool hasLastLoc = false;
    size_t emittedAttrs = 0;
    while (emittedAttrs < attributeCount) {
        bool found = false;
        u32 minLoc = 0;
        for (size_t i = 0; i < attributeCount; ++i) {
            const u32 loc = desc.attributes[i].location;
            if (hasLastLoc && static_cast<u64>(loc) <= lastLoc) {
                continue;
            }
            if (!found || loc < minLoc) {
                found = true;
                minLoc = loc;
            }
        }
        if (!found) {
            break;
        }
        for (size_t i = 0; i < attributeCount; ++i) {
            if (desc.attributes[i].location == minLoc) {
                const VertexAttribute& a = desc.attributes[i];
                const u64 words[4] = {a.location, a.bufferSlot, static_cast<u64>(a.format), a.offset};
                hash = Hash64(words, sizeof(words), hash);
                ++emittedAttrs;
            }
        }
        lastLoc = minLoc;
        hasLastLoc = true;
    }
    return hash;
}

Result<void> CompileVertexLayout(const VertexLayoutDesc& desc, const Limits& limits, AllocatorContext allocator,
                                 CompiledVertexLayout& out, String* outDiagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.VertexLayout", "invalid allocator", 0));
    }
    if ((desc.buffers.Size() != 0 && desc.buffers.Data() == nullptr) ||
        (desc.attributes.Size() != 0 && desc.attributes.Data() == nullptr)) {
        SetPipelineDiagnostic(outDiagnostic, allocator, "non-empty vertex layout span has null data pointer");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.VertexLayout",
                                                         "non-empty vertex layout span has null data", 0));
    }
    if (desc.buffers.Size() > limits.maxVertexBuffers) {
        SetPipelineDiagnostic(outDiagnostic, allocator, "vertex buffer count exceeds maxVertexBuffers");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.VertexLayout", "too many vertex buffers", 1));
    }
    if (desc.attributes.Size() > limits.maxVertexAttributes) {
        SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute count exceeds maxVertexAttributes");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.VertexLayout", "too many vertex attributes", 2));
    }
    Array<NormalizedVertexBuffer> buffers(allocator);
    if (!buffers.Reserve(desc.buffers.Size())) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.VertexLayout", "buffer allocation failed", 0));
    }
    for (size_t i = 0; i < desc.buffers.Size(); ++i) {
        const VertexBufferLayout& buffer = desc.buffers[i];
        const u32 maxStride = limits.maxVertexBufferStride == 0u ? 4096u : limits.maxVertexBufferStride;
        if (buffer.slot >= limits.maxVertexBuffers || buffer.stride == 0 || buffer.stride > maxStride) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "invalid vertex buffer slot or stride");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.VertexLayout", "invalid vertex buffer slot or stride", static_cast<u32>(i + 1)));
        }
        if (buffer.perInstance && !limits.supportsInstancedStepRate) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "instanced vertex step rate is unsupported");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.VertexLayout", "instanced vertex step rate is unsupported", static_cast<u32>(i + 1)));
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.buffers[j].slot == buffer.slot) {
                SetPipelineDiagnostic(outDiagnostic, allocator, "duplicate vertex buffer slot");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.VertexLayout", "duplicate vertex buffer slot", static_cast<u32>(i + 1)));
            }
        }
        NormalizedVertexBuffer normalized;
        normalized.slot = buffer.slot;
        normalized.stride = buffer.stride;
        normalized.perInstance = buffer.perInstance;
        if (!buffers.TryPushBack(normalized)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.VertexLayout", "buffer push failed", 0));
        }
    }
    Array<NormalizedVertexAttribute> attributes(allocator);
    if (!attributes.Reserve(desc.attributes.Size())) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.VertexLayout", "attribute allocation failed", 0));
    }
    for (size_t i = 0; i < desc.attributes.Size(); ++i) {
        const VertexAttribute& attribute = desc.attributes[i];
        if (!IsValidVertexFormat(attribute.format)) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "unknown vertex attribute format");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.VertexLayout", "unknown vertex attribute format", static_cast<u32>(i + 1)));
        }
        if (IsVertexFormatInteger(attribute.format) && !limits.supportsIntegerVertexAttributes) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "integer vertex attributes are unsupported");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.VertexLayout", "integer vertex attributes are unsupported", static_cast<u32>(i + 1)));
        }
        if (attribute.location >= limits.maxVertexAttributes) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute location exceeds limit");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.VertexLayout", "vertex attribute location exceeds limit", static_cast<u32>(i + 1)));
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.attributes[j].location == attribute.location) {
                SetPipelineDiagnostic(outDiagnostic, allocator, "duplicate vertex attribute location");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.VertexLayout", "duplicate vertex attribute location", static_cast<u32>(i + 1)));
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
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.VertexLayout", "vertex attribute buffer slot not declared", static_cast<u32>(i + 1)));
        }
        const u32 byteSize = VertexFormatByteSize(attribute.format);
        if (attribute.offset > buffer->stride || static_cast<u64>(byteSize) > buffer->stride - attribute.offset) {
            SetPipelineDiagnostic(outDiagnostic, allocator, "vertex attribute exceeds stride (out of bounds)");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.VertexLayout", "vertex attribute out of bounds for stride", static_cast<u32>(i + 1)));
        }
        NormalizedVertexAttribute normalized;
        normalized.location = attribute.location;
        normalized.bufferSlot = attribute.bufferSlot;
        normalized.format = attribute.format;
        normalized.offset = attribute.offset;
        normalized.componentCount = VertexFormatComponentCount(attribute.format);
        normalized.byteSize = byteSize;
        if (!attributes.TryPushBack(normalized)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.VertexLayout", "attribute push failed", 0));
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
                                         String* outDiagnostic, DeviceTier tier) noexcept {
    if (desc.layout.value == 0 || desc.vertexShader.value == 0 || desc.fragmentShader.value == 0) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "pipeline requires layout and shader handles");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.Pipeline", "pipeline requires valid layout and shader handles", 1));
    }
    if (static_cast<u8>(desc.primitive.topology) > static_cast<u8>(PrimitiveTopology::PointList) ||
        static_cast<u8>(desc.primitive.cullMode) > static_cast<u8>(CullMode::Back) ||
        static_cast<u8>(desc.primitive.frontFace) > static_cast<u8>(FrontFace::Clockwise)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "unsupported primitive state", 2));
    }
    if (!IsValidSampleCount(desc.sampleCount)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "unsupported sample count", 3));
    }
    if (desc.colorTargets.Size() != 0 && desc.colorTargets.Data() == nullptr) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "non-empty colorTargets span has null data pointer");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline",
                                                         "non-empty colorTargets span has null data", 4));
    }
    if (desc.colorTargets.Size() > limits.maxColorAttachments) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.Pipeline", "color target count exceeds limit", 4));
    }
    if (desc.colorTargets.IsEmpty() && desc.depthStencil.format == Format::Undefined) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline", "render pipeline has no color or depth attachment", 5));
    }
    for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
        const ColorTargetState& target = desc.colorTargets[i];
        if (!IsKnownFormat(target.format) || !IsColorFormat(target.format)) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "color target format is not a color format");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline", "invalid color target format", static_cast<u32>(i + 1)));
        }
        const FormatCapabilities caps = GetFormatCapabilities(target.format, tier);
        if (caps.status != CapabilityStatus::Supported || !caps.renderAttachment ||
            (caps.msaaSampleMask & SampleCountBit(desc.sampleCount)) == 0) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "color target format cannot be rendered at sample count");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "color target format or sample count unsupported", static_cast<u32>(i + 1)));
        }
        if ((target.writeMask & static_cast<u8>(~0x0Fu)) != 0) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline", "invalid color write mask", static_cast<u32>(i + 1)));
        }
        if (target.blend.enabled) {
            if (!caps.blendable) {
                SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "blend enabled on non-blendable color format");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "format is not blendable", static_cast<u32>(i + 1)));
            }
            if (!IsValidBlendComponent(target.blend.color) || !IsValidBlendComponent(target.blend.alpha)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "unsupported blend factor or operation", static_cast<u32>(i + 1)));
            }
        }
    }
    const DepthStencilState& depth = desc.depthStencil;
    if (!IsValidCompareOp(depth.depthCompare)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "unsupported depth compare operation", 6));
    }
    if (depth.format == Format::Undefined) {
        if (depth.depthWriteEnabled || depth.depthCompare != CompareOp::Always || depth.stencilEnabled) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "depth/stencil write configured without depth attachment");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline", "depth/stencil state requires depth attachment", 7));
        }
    } else {
        if (!IsKnownFormat(depth.format) || (!IsDepthFormat(depth.format) && !IsStencilFormat(depth.format))) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline", "depth attachment format is not depth/stencil", 8));
        }
        const FormatCapabilities caps = GetFormatCapabilities(depth.format, tier);
        if (caps.status != CapabilityStatus::Supported || !caps.renderAttachment ||
            (caps.msaaSampleMask & SampleCountBit(desc.sampleCount)) == 0) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "depth attachment format unsupported at sample count", 9));
        }
        if (depth.stencilEnabled) {
            if (!IsStencilFormat(depth.format)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Pipeline", "stencil state requires stencil format", 10));
            }
            if (!IsValidStencilFace(depth.stencilFront) || !IsValidStencilFace(depth.stencilBack)) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Pipeline", "unsupported stencil compare or operation", 11));
            }
        }
    }
    if (desc.programDesc != nullptr) {
        const Result<void> programResult =
                ValidatePipelineProgramDesc(*desc.programDesc, desc, limits, BackendType::Auto, outDiagnostic);
        if (programResult.IsErr()) {
            return programResult;
        }
    }
    return Result<void>::Success();
}

Result<void> ValidatePipelineProgramDesc(const PipelineProgramDesc& programDesc, const RenderPipelineDesc& pipelineDesc,
                                         const Limits& limits, BackendType deviceBackend,
                                         String* outDiagnostic) noexcept {
    if (programDesc.version != kPipelineProgramDescVersion1) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "unsupported PipelineProgramDesc version");
        return ProgramFail(ErrorCode::UnsupportedPlatform, "unsupported PipelineProgramDesc version", 1);
    }
    if (programDesc.structSize != sizeof(PipelineProgramDesc)) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "PipelineProgramDesc structSize mismatch for v1");
        return ProgramFail(ErrorCode::InvalidArgument, "PipelineProgramDesc structSize does not match v1", 2);
    }
    if ((programDesc.inputs.Size() != 0 && programDesc.inputs.Data() == nullptr) ||
        (programDesc.uniformRanges.Size() != 0 && programDesc.uniformRanges.Data() == nullptr) ||
        (programDesc.uniformBlocks.Size() != 0 && programDesc.uniformBlocks.Data() == nullptr) ||
        (programDesc.combinedSamplers.Size() != 0 && programDesc.combinedSamplers.Data() == nullptr) ||
        (programDesc.metalBindings.Size() != 0 && programDesc.metalBindings.Data() == nullptr) ||
        (pipelineDesc.vertexLayout.attributes.Size() != 0 && pipelineDesc.vertexLayout.attributes.Data() == nullptr)) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "non-empty programDesc span has null data pointer");
        return ProgramFail(ErrorCode::InvalidArgument, "non-empty programDesc span has null data", 3);
    }
    if (static_cast<u8>(programDesc.outputOrientation) > static_cast<u8>(PipelineOutputOrientation::OffscreenFbo) ||
        static_cast<u8>(programDesc.targetBackend) > static_cast<u8>(BackendType::WebGPU)) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "invalid programDesc targetBackend or orientation");
        return ProgramFail(ErrorCode::InvalidArgument, "invalid programDesc target or orientation", 4);
    }
    if (deviceBackend != BackendType::Auto && programDesc.targetBackend != BackendType::Auto &&
        programDesc.targetBackend != deviceBackend) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "programDesc targetBackend mismatches device backend");
        return ProgramFail(ErrorCode::UnsupportedPlatform, "programDesc targetBackend mismatches device", 5);
    }

    // 1. Enforce strict upper bounds on every span before O(N^2) checks and deep copies.
    constexpr size_t kMaxUniformRanges = 256u;
    constexpr size_t kMaxUniformBlocksCap = 256u;
    constexpr size_t kMaxCombinedSamplers = 64u;
    constexpr size_t kMaxMetalBindings = 256u;
    const u64 maxLogicalSlots =
            static_cast<u64>(limits.maxBindGroups) * static_cast<u64>(limits.maxBindingsPerBindGroup);
    const size_t maxUniformBlocks =
            maxLogicalSlots < kMaxUniformBlocksCap ? static_cast<size_t>(maxLogicalSlots) : kMaxUniformBlocksCap;
    if (programDesc.uniformRanges.Size() > kMaxUniformRanges) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "programDesc uniformRanges exceeds hard cap");
        return ProgramFail(ErrorCode::OutOfCapacity, "programDesc uniformRanges exceeds limit", 6);
    }
    if (programDesc.uniformBlocks.Size() > maxUniformBlocks) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "programDesc uniformBlocks exceeds hard cap");
        return ProgramFail(ErrorCode::OutOfCapacity, "programDesc uniformBlocks exceeds limit", 6);
    }
    if (programDesc.combinedSamplers.Size() > kMaxCombinedSamplers) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "programDesc combinedSamplers exceeds hard cap");
        return ProgramFail(ErrorCode::OutOfCapacity, "programDesc combinedSamplers exceeds limit", 6);
    }
    if (programDesc.metalBindings.Size() > kMaxMetalBindings) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "programDesc metalBindings exceeds hard cap");
        return ProgramFail(ErrorCode::OutOfCapacity, "programDesc metalBindings exceeds limit", 6);
    }

    // 2. Validate VS inputs against declared vertex layout attributes.
    if (programDesc.inputs.Size() > limits.maxVertexAttributes) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "programDesc input count exceeds maxVertexAttributes");
        return ProgramFail(ErrorCode::OutOfCapacity, "programDesc input count exceeds limit", 6);
    }
    for (size_t i = 0; i < programDesc.inputs.Size(); ++i) {
        const u32 pos = static_cast<u32>(i + 1);
        const PipelineShaderInputDesc& input = programDesc.inputs[i];
        if (input.location >= limits.maxVertexAttributes) {
            return ProgramFail(ErrorCode::OutOfCapacity, "shader input location exceeds limit", pos);
        }
        if ((input.scalar != ShaderScalarType::Float32 && input.scalar != ShaderScalarType::Uint32) ||
            input.components == 0 || input.components > 4u) {
            return ProgramFail(ErrorCode::InvalidArgument, "invalid shader input scalar type or component count", pos);
        }
        for (size_t j = 0; j < i; ++j) {
            if (programDesc.inputs[j].location == input.location) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate shader input location", pos);
            }
        }
        const VertexAttribute* matchedAttr = nullptr;
        for (size_t a = 0; a < pipelineDesc.vertexLayout.attributes.Size(); ++a) {
            if (pipelineDesc.vertexLayout.attributes[a].location == input.location) {
                matchedAttr = &pipelineDesc.vertexLayout.attributes[a];
                break;
            }
        }
        if (matchedAttr == nullptr) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "shader input location missing from pipeline vertexLayout");
            return ProgramFail(ErrorCode::NotFound, "shader input missing in vertex layout", pos);
        }
        if (!IsValidVertexFormat(matchedAttr->format) ||
            VertexFormatComponentCount(matchedAttr->format) != input.components) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "vertex attribute component count mismatches shader input");
            return ProgramFail(ErrorCode::InvalidArgument, "vertex attribute components mismatch shader input", pos);
        }
        const bool isIntAttr = IsVertexFormatInteger(matchedAttr->format);
        if ((input.scalar == ShaderScalarType::Uint32) != isIntAttr) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "vertex attribute integer/float interpretation mismatches shader input");
            return ProgramFail(ErrorCode::InvalidArgument, "vertex attribute scalar kind mismatches shader input", pos);
        }
    }

    // 3. Validate uniform constant ranges using subtraction-safe bounds checks.
    for (size_t i = 0; i < programDesc.uniformRanges.Size(); ++i) {
        const u32 pos = static_cast<u32>(i + 1);
        const PipelineUniformRangeDesc& range = programDesc.uniformRanges[i];
        if (range.group >= limits.maxBindGroups || range.binding >= limits.maxBindingsPerBindGroup) {
            return ProgramFail(ErrorCode::OutOfCapacity, "uniform range group or binding exceeds limits", pos);
        }
        if (range.visibility == ShaderStage::None || range.byteSize == 0 || range.blockByteSize == 0) {
            return ProgramFail(ErrorCode::InvalidArgument, "uniform range requires stage visibility and nonzero sizes", pos);
        }
        if (range.blockByteSize > limits.maxUniformBufferBindingSize) {
            return ProgramFail(ErrorCode::OutOfCapacity, "uniform block size exceeds device limit", pos);
        }
        if (range.byteOffset > range.blockByteSize || range.byteSize > range.blockByteSize - range.byteOffset) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{}, "uniform range exceeds block byte size");
            return ProgramFail(ErrorCode::InvalidArgument, "uniform range exceeds uniform block bounds", pos);
        }
        const PipelineUniformBlockMapping* ownerBlock = nullptr;
        for (size_t b = 0; b < programDesc.uniformBlocks.Size(); ++b) {
            const PipelineUniformBlockMapping& candidate = programDesc.uniformBlocks[b];
            if (candidate.group == range.group && candidate.binding == range.binding) {
                ownerBlock = &candidate;
                break;
            }
        }
        if (ownerBlock == nullptr || ownerBlock->byteSize != range.blockByteSize ||
            (static_cast<u32>(range.visibility) & ~static_cast<u32>(ownerBlock->visibility)) != 0u) {
            SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                                  "uniform range mismatches declared uniform block size or stage visibility");
            return ProgramFail(ErrorCode::InvalidArgument, "uniform range mismatches declared uniform block", pos);
        }
    }

    // 4. Validate merged uniform block bindings.
    auto validateAliases = [](const PipelineStageAlias* aliases, u32 aliasCount, ShaderStage visibility,
                              bool requireNonEmpty, u32 pos) noexcept -> Result<void> {
        for (u32 a = 0; a < aliasCount; ++a) {
            const PipelineStageAlias& alias = aliases[a];
            if (!IsSingleGraphicsStage(alias.stage) || !HasStage(visibility, alias.stage) ||
                (alias.name.Size() != 0 && alias.name.Data() == nullptr) || HasEmbeddedNul(alias.name) ||
                (requireNonEmpty && (alias.name.IsEmpty() || alias.name.Data() == nullptr))) {
                return ProgramFail(ErrorCode::InvalidArgument, "invalid stage alias", pos);
            }
            for (u32 prev = 0; prev < a; ++prev) {
                if (aliases[prev].stage == alias.stage) {
                    return ProgramFail(ErrorCode::AlreadyExists, "duplicate alias stage", pos);
                }
            }
        }
        return Result<void>::Success();
    };
    const bool requiresWebGlNames =
            programDesc.targetBackend == BackendType::WebGL2 || deviceBackend == BackendType::WebGL2;
    for (size_t i = 0; i < programDesc.uniformBlocks.Size(); ++i) {
        const u32 pos = static_cast<u32>(i + 1);
        const PipelineUniformBlockMapping& block = programDesc.uniformBlocks[i];
        if (block.group >= limits.maxBindGroups || block.binding >= limits.maxBindingsPerBindGroup) {
            return ProgramFail(ErrorCode::OutOfCapacity, "uniform block group or binding exceeds limits", pos);
        }
        if (block.visibility == ShaderStage::None || block.aliasCount > block.aliases.Size()) {
            return ProgramFail(ErrorCode::InvalidArgument, "uniform block visibility or aliasCount invalid", pos);
        }
        if (requiresWebGlNames && block.aliasCount == 0u) {
            return ProgramFail(ErrorCode::InvalidArgument, "WebGL2 uniform block requires explicit stage alias name", pos);
        }
        if (block.byteSize > limits.maxUniformBufferBindingSize) {
            return ProgramFail(ErrorCode::OutOfCapacity, "uniform block byteSize exceeds limit", pos);
        }
        const Result<void> aliasCheck =
                validateAliases(block.aliases.Data(), block.aliasCount, block.visibility, true, pos);
        if (aliasCheck.IsErr()) {
            return aliasCheck;
        }
        for (size_t j = 0; j < i; ++j) {
            const PipelineUniformBlockMapping& other = programDesc.uniformBlocks[j];
            if ((other.group == block.group && other.binding == block.binding) ||
                other.bindingPoint == block.bindingPoint) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate uniform block logical or target binding", pos);
            }
            if (AliasesShareName(block.aliases.Data(), block.aliasCount, other.aliases.Data(), other.aliasCount)) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate uniform block alias name", pos);
            }
        }
    }

    // 5. Validate combined image-sampler bindings (single image with multiple
    //    distinct samplers on distinct texture units is explicitly supported).
    u32 vertexTextureUnits = 0;
    u32 fragmentTextureUnits = 0;
    const u32 maxVertexUnits = EffectiveVertexTextureUnits(limits);
    const u32 maxFragmentUnits = EffectiveFragmentTextureUnits(limits);
    const u32 maxCombinedUnits = EffectiveCombinedTextureUnits(limits);
    for (size_t i = 0; i < programDesc.combinedSamplers.Size(); ++i) {
        const u32 pos = static_cast<u32>(i + 1);
        const PipelineCombinedSamplerMapping& pair = programDesc.combinedSamplers[i];
        if (pair.imageGroup >= limits.maxBindGroups || pair.imageBinding >= limits.maxBindingsPerBindGroup ||
            pair.samplerGroup >= limits.maxBindGroups || pair.samplerBinding >= limits.maxBindingsPerBindGroup) {
            return ProgramFail(ErrorCode::OutOfCapacity, "combined sampler group or binding exceeds limits", pos);
        }
        if (pair.visibility == ShaderStage::None || pair.aliasCount > pair.aliases.Size()) {
            return ProgramFail(ErrorCode::InvalidArgument, "combined sampler visibility or aliasCount invalid", pos);
        }
        if (requiresWebGlNames && pair.aliasCount == 0u) {
            return ProgramFail(ErrorCode::InvalidArgument, "WebGL2 combined sampler requires explicit stage alias name", pos);
        }
        if (pair.textureUnit >= maxCombinedUnits) {
            return ProgramFail(ErrorCode::OutOfCapacity, "combined sampler textureUnit exceeds device unit limit", pos);
        }
        const Result<void> aliasCheck =
                validateAliases(pair.aliases.Data(), pair.aliasCount, pair.visibility, requiresWebGlNames, pos);
        if (aliasCheck.IsErr()) {
            return aliasCheck;
        }
        for (size_t j = 0; j < i; ++j) {
            const PipelineCombinedSamplerMapping& other = programDesc.combinedSamplers[j];
            if (other.textureUnit == pair.textureUnit) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate combined sampler texture unit", pos);
            }
            if (other.imageGroup == pair.imageGroup && other.imageBinding == pair.imageBinding &&
                other.samplerGroup == pair.samplerGroup && other.samplerBinding == pair.samplerBinding) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate combined image-sampler pair", pos);
            }
            if (AliasesShareName(pair.aliases.Data(), pair.aliasCount, other.aliases.Data(), other.aliasCount)) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate combined sampler alias name", pos);
            }
        }
        for (size_t u = 0; u < programDesc.uniformBlocks.Size(); ++u) {
            const PipelineUniformBlockMapping& block = programDesc.uniformBlocks[u];
            if (AliasesShareName(pair.aliases.Data(), pair.aliasCount, block.aliases.Data(), block.aliasCount)) {
                return ProgramFail(ErrorCode::AlreadyExists,
                                   "alias name collides between uniform block and combined sampler", pos);
            }
        }
        if (HasStage(pair.visibility, ShaderStage::Vertex)) {
            ++vertexTextureUnits;
        }
        if (HasStage(pair.visibility, ShaderStage::Fragment)) {
            ++fragmentTextureUnits;
        }
    }
    if (vertexTextureUnits > maxVertexUnits) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                              "combined sampler count exceeds vertex stage texture unit limit");
        return ProgramFail(ErrorCode::OutOfCapacity, "combined samplers exceed vertex texture unit limit", 7);
    }
    if (fragmentTextureUnits > maxFragmentUnits) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                              "combined sampler count exceeds fragment stage texture unit limit");
        return ProgramFail(ErrorCode::OutOfCapacity, "combined samplers exceed fragment texture unit limit", 7);
    }
    if (programDesc.combinedSamplers.Size() > maxCombinedUnits) {
        SetPipelineDiagnostic(outDiagnostic, AllocatorContext{},
                              "combined sampler count exceeds combined texture unit limit");
        return ProgramFail(ErrorCode::OutOfCapacity, "combined samplers exceed combined texture unit limit", 7);
    }

    // 6. Validate optional Metal per-stage bindings.
#if defined(__EMSCRIPTEN__)
    if (!programDesc.metalBindings.IsEmpty()) {
        return ProgramFail(ErrorCode::UnsupportedPlatform, "Metal bindings are unsupported on WebGL2", 1);
    }
#else
    for (size_t i = 0; i < programDesc.metalBindings.Size(); ++i) {
        const u32 pos = static_cast<u32>(i + 1);
        const PipelineMetalBinding& mb = programDesc.metalBindings[i];
        if (!IsSingleGraphicsStage(mb.stage) || static_cast<u8>(mb.type) > static_cast<u8>(BindingType::Sampler)) {
            return ProgramFail(ErrorCode::InvalidArgument, "invalid Metal binding stage or type", pos);
        }
        if (mb.group >= limits.maxBindGroups || mb.binding >= limits.maxBindingsPerBindGroup) {
            return ProgramFail(ErrorCode::OutOfCapacity, "Metal binding group or binding exceeds limits", pos);
        }
        for (size_t j = 0; j < i; ++j) {
            const PipelineMetalBinding& other = programDesc.metalBindings[j];
            if (other.stage == mb.stage && other.group == mb.group && other.binding == mb.binding &&
                other.element == mb.element) {
                return ProgramFail(ErrorCode::AlreadyExists, "duplicate Metal stage binding", pos);
            }
        }
    }
#endif

    return Result<void>::Success();
}

namespace {

[[nodiscard]] NOVA_RHI_PIPE_NOINLINE bool CopyStageAliases(const PipelineStageAlias* srcAliases, size_t maxAliases,
                                                           u32 aliasCount, AllocatorContext allocator,
                                                           OwnedPipelineStageAlias* dstAliases) noexcept {
    const u32 count = aliasCount < maxAliases ? aliasCount : static_cast<u32>(maxAliases);
    for (u32 a = 0; a < count; ++a) {
        if (srcAliases[a].name.Size() != 0 && srcAliases[a].name.Data() == nullptr) {
            return false;
        }
        dstAliases[a].stage = srcAliases[a].stage;
        dstAliases[a].mayOptimize = srcAliases[a].mayOptimize;
        dstAliases[a].name = String(allocator);
        if (!dstAliases[a].name.TryAssign(srcAliases[a].name)) {
            return false;
        }
    }
    return true;
}

} // namespace

NOVA_RHI_PIPE_NOINLINE Result<void> CopyPipelineProgramDesc(const PipelineProgramDesc& src, AllocatorContext allocator,
                                                            OwnedPipelineProgramDesc& out) noexcept {
    if (!allocator.IsValid()) {
        return ProgramFail(ErrorCode::InvalidArgument, "invalid allocator for programDesc copy", 1);
    }
    if ((src.inputs.Size() != 0 && src.inputs.Data() == nullptr) ||
        (src.uniformRanges.Size() != 0 && src.uniformRanges.Data() == nullptr) ||
        (src.uniformBlocks.Size() != 0 && src.uniformBlocks.Data() == nullptr) ||
        (src.combinedSamplers.Size() != 0 && src.combinedSamplers.Data() == nullptr) ||
        (src.metalBindings.Size() != 0 && src.metalBindings.Data() == nullptr)) {
        return ProgramFail(ErrorCode::InvalidArgument, "non-empty programDesc span has null data", 1);
    }
    OwnedPipelineProgramDesc copy;
    copy.version = src.version;
    copy.targetBackend = src.targetBackend;
    copy.outputOrientation = src.outputOrientation;
    copy.contentHash = HashProgramDesc(src, 0x50524F47u);
    copy.vertexPayloadDigest = src.vertexPayloadDigest;
    copy.fragmentPayloadDigest = src.fragmentPayloadDigest;
    copy.mappingDigest = src.mappingDigest;
    copy.inputs = Array<PipelineShaderInputDesc>(allocator);
    copy.uniformRanges = Array<PipelineUniformRangeDesc>(allocator);
    copy.uniformBlocks = Array<OwnedPipelineUniformBlockMapping>(allocator);
    copy.combinedSamplers = Array<OwnedPipelineCombinedSamplerMapping>(allocator);
    copy.metalBindings = Array<PipelineMetalBinding>(allocator);

    u32 failPos = 0u;
    bool ok = copy.inputs.Reserve(src.inputs.Size()) && copy.uniformRanges.Reserve(src.uniformRanges.Size()) &&
              copy.uniformBlocks.Reserve(src.uniformBlocks.Size()) &&
              copy.combinedSamplers.Reserve(src.combinedSamplers.Size());
#if !defined(__EMSCRIPTEN__)
    ok = ok && copy.metalBindings.Reserve(src.metalBindings.Size());
#endif
    if (!ok) {
        failPos = 2u;
    }
    for (size_t i = 0; ok && i < src.inputs.Size(); ++i) {
        if (!copy.inputs.TryPushBack(src.inputs[i])) {
            ok = false;
            failPos = 3u;
        }
    }
    for (size_t i = 0; ok && i < src.uniformRanges.Size(); ++i) {
        if (!copy.uniformRanges.TryPushBack(src.uniformRanges[i])) {
            ok = false;
            failPos = 4u;
        }
    }
    for (size_t i = 0; ok && i < src.uniformBlocks.Size(); ++i) {
        const PipelineUniformBlockMapping& s = src.uniformBlocks[i];
        OwnedPipelineUniformBlockMapping dst;
        dst.group = s.group;
        dst.binding = s.binding;
        dst.bindingPoint = s.bindingPoint;
        dst.visibility = s.visibility;
        dst.byteSize = s.byteSize;
        dst.aliasCount = s.aliasCount;
        if (!CopyStageAliases(s.aliases.Data(), s.aliases.Size(), s.aliasCount, allocator, dst.aliases.Data())) {
            ok = false;
            failPos = 5u;
        } else if (!copy.uniformBlocks.TryPushBack(std::move(dst))) {
            ok = false;
            failPos = 6u;
        }
    }
    for (size_t i = 0; ok && i < src.combinedSamplers.Size(); ++i) {
        const PipelineCombinedSamplerMapping& s = src.combinedSamplers[i];
        OwnedPipelineCombinedSamplerMapping dst;
        dst.imageGroup = s.imageGroup;
        dst.imageBinding = s.imageBinding;
        dst.samplerGroup = s.samplerGroup;
        dst.samplerBinding = s.samplerBinding;
        dst.textureUnit = s.textureUnit;
        dst.visibility = s.visibility;
        dst.aliasCount = s.aliasCount;
        if (!CopyStageAliases(s.aliases.Data(), s.aliases.Size(), s.aliasCount, allocator, dst.aliases.Data())) {
            ok = false;
            failPos = 7u;
        } else if (!copy.combinedSamplers.TryPushBack(std::move(dst))) {
            ok = false;
            failPos = 8u;
        }
    }
#if !defined(__EMSCRIPTEN__)
    for (size_t i = 0; ok && i < src.metalBindings.Size(); ++i) {
        if (!copy.metalBindings.TryPushBack(src.metalBindings[i])) {
            ok = false;
            failPos = 9u;
        }
    }
#endif
    if (!ok) {
        return ProgramFail(ErrorCode::OutOfMemory, "programDesc deep copy failed", failPos);
    }
    out = std::move(copy);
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
    if (desc.depthStencil.stencilEnabled) {
        const u64 stencilWords[5] = {
                static_cast<u64>(desc.depthStencil.stencilReadMask),
                static_cast<u64>(desc.depthStencil.stencilWriteMask),
                static_cast<u64>(desc.depthStencil.stencilReference),
                static_cast<u64>(desc.depthStencil.stencilFront.compare) |
                        (static_cast<u64>(desc.depthStencil.stencilFront.failOp) << 8u) |
                        (static_cast<u64>(desc.depthStencil.stencilFront.depthFailOp) << 16u) |
                        (static_cast<u64>(desc.depthStencil.stencilFront.passOp) << 24u),
                static_cast<u64>(desc.depthStencil.stencilBack.compare) |
                        (static_cast<u64>(desc.depthStencil.stencilBack.failOp) << 8u) |
                        (static_cast<u64>(desc.depthStencil.stencilBack.depthFailOp) << 16u) |
                        (static_cast<u64>(desc.depthStencil.stencilBack.passOp) << 24u),
        };
        lo = Hash64(stencilWords, sizeof(stencilWords), lo);
    }
    u64 hi = Hash64(&lo, sizeof(lo), 0x50495046u);
    const u64 colorCount = desc.colorTargets.Data() != nullptr ? static_cast<u64>(desc.colorTargets.Size()) : 0u;
    hi = Hash64(&colorCount, sizeof(colorCount), hi);
    if (desc.colorTargets.Data() != nullptr) {
        for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
            const ColorTargetState& target = desc.colorTargets[i];
            const u64 blendWords[4] = {
                    static_cast<u64>(target.format) | (static_cast<u64>(target.writeMask) << 16) |
                            (static_cast<u64>(target.blend.enabled ? 1u : 0u) << 24),
                    target.blend.enabled
                            ? (static_cast<u64>(target.blend.color.srcFactor) |
                               (static_cast<u64>(target.blend.color.dstFactor) << 8) |
                               (static_cast<u64>(target.blend.color.operation) << 16))
                            : 0u,
                    target.blend.enabled
                            ? (static_cast<u64>(target.blend.alpha.srcFactor) |
                               (static_cast<u64>(target.blend.alpha.dstFactor) << 8) |
                               (static_cast<u64>(target.blend.alpha.operation) << 16))
                            : 0u,
                    static_cast<u64>(i)};
            hi = Hash64(blendWords, sizeof(blendWords), hi);
        }
    }
    const u64 hasProgramDesc = desc.programDesc != nullptr ? 1u : 0u;
    lo = Hash64(&hasProgramDesc, sizeof(hasProgramDesc), lo);
    if (desc.programDesc != nullptr) {
        const u64 progHash = HashProgramDesc(*desc.programDesc, 0x50524F47u);
        lo = Hash64(&progHash, sizeof(progHash), lo);
        hi = Hash64(&progHash, sizeof(progHash), hi);
    }
    if (hi == 0 && lo == 0) {
        hi = 1;
    }
    PipelineKey128 key;
    key.lo = lo;
    key.hi = hi;
    return key;
}

PipelineKey128 ComputeCanonicalPipelineKey(const RenderPipelineDesc& desc, u32 domainTag) noexcept {
    const u64 vertexLayoutHash = ComputeCanonicalVertexLayoutHash(desc.vertexLayout);
    PipelineKey128 key = ComputePipelineKey(desc, vertexLayoutHash);
    if (domainTag != 0u) {
        const u64 tagWord = static_cast<u64>(domainTag);
        key.lo = Hash64(&tagWord, sizeof(tagWord), key.lo ^ UINT64_C(0x444F4D41494E3031));
        key.hi = Hash64(&tagWord, sizeof(tagWord), key.hi ^ UINT64_C(0x444F4D41494E3032));
        if (key.lo == 0 && key.hi == 0) {
            key.hi = 1;
        }
    }
    return key;
}

bool RenderPipelineDescMatchesInfo(const RenderPipelineDesc& desc, const RenderPipelineInfo& info) noexcept {
    if (!desc.layout.IsValid() || !desc.vertexShader.IsValid() || !desc.fragmentShader.IsValid()) {
        return false;
    }
    if (desc.layout != info.layout || desc.vertexShader != info.vertexShader ||
        desc.fragmentShader != info.fragmentShader || desc.sampleCount != info.sampleCount) {
        return false;
    }
    if (desc.primitive.topology != info.primitive.topology || desc.primitive.cullMode != info.primitive.cullMode ||
        desc.primitive.frontFace != info.primitive.frontFace) {
        return false;
    }
    if (desc.depthStencil.format != info.depthStencil.format ||
        desc.depthStencil.depthWriteEnabled != info.depthStencil.depthWriteEnabled ||
        desc.depthStencil.depthCompare != info.depthStencil.depthCompare ||
        desc.depthStencil.stencilEnabled != info.depthStencil.stencilEnabled) {
        return false;
    }
    if (desc.depthStencil.stencilEnabled) {
        if (desc.depthStencil.stencilReadMask != info.depthStencil.stencilReadMask ||
            desc.depthStencil.stencilWriteMask != info.depthStencil.stencilWriteMask ||
            desc.depthStencil.stencilReference != info.depthStencil.stencilReference ||
            !StencilFaceEqual(desc.depthStencil.stencilFront, info.depthStencil.stencilFront) ||
            !StencilFaceEqual(desc.depthStencil.stencilBack, info.depthStencil.stencilBack)) {
            return false;
        }
    }
    if ((desc.colorTargets.Size() != 0 && desc.colorTargets.Data() == nullptr) ||
        desc.colorTargets.Size() != static_cast<size_t>(info.colorTargetCount) ||
        desc.colorTargets.Size() > info.colorTargets.Size()) {
        return false;
    }
    for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
        const ColorTargetState& a = desc.colorTargets[i];
        const ColorTargetState& b = info.colorTargets[i];
        if (a.format != b.format || a.writeMask != b.writeMask || a.blend.enabled != b.blend.enabled) {
            return false;
        }
        if (a.blend.enabled &&
            (!BlendComponentEqual(a.blend.color, b.blend.color) ||
             !BlendComponentEqual(a.blend.alpha, b.blend.alpha))) {
            return false;
        }
    }
    // Canonical vertex buffer and attribute comparison (order-independent on desc).
    if ((desc.vertexLayout.buffers.Size() != 0 && desc.vertexLayout.buffers.Data() == nullptr) ||
        (desc.vertexLayout.attributes.Size() != 0 && desc.vertexLayout.attributes.Data() == nullptr) ||
        desc.vertexLayout.buffers.Size() != info.vertexBuffers.Size() ||
        desc.vertexLayout.attributes.Size() != info.vertexAttributes.Size()) {
        return false;
    }
    for (size_t i = 0; i < info.vertexBuffers.Size(); ++i) {
        const NormalizedVertexBuffer& expected = *info.vertexBuffers.TryGet(i);
        bool matched = false;
        for (size_t j = 0; j < desc.vertexLayout.buffers.Size(); ++j) {
            const VertexBufferLayout& candidate = desc.vertexLayout.buffers[j];
            if (candidate.slot == expected.slot && candidate.stride == expected.stride &&
                candidate.perInstance == expected.perInstance) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }
    for (size_t i = 0; i < info.vertexAttributes.Size(); ++i) {
        const NormalizedVertexAttribute& expected = *info.vertexAttributes.TryGet(i);
        bool matched = false;
        for (size_t j = 0; j < desc.vertexLayout.attributes.Size(); ++j) {
            const VertexAttribute& candidate = desc.vertexLayout.attributes[j];
            if (candidate.location == expected.location && candidate.bufferSlot == expected.bufferSlot &&
                candidate.format == expected.format && candidate.offset == expected.offset) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }
    const bool hasDescProgram = desc.programDesc != nullptr;
    if (hasDescProgram != info.hasProgramDesc) {
        return false;
    }
    if (hasDescProgram && !ProgramDescMatchesOwned(*desc.programDesc, info.programDesc)) {
        return false;
    }
    return true;
}

} // namespace nova::rhi
