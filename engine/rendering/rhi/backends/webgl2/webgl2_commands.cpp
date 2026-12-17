#include "backends/webgl2/webgl2_internal.hpp"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#include <emscripten/html5_webgl.h>
#endif

namespace nova::rhi::webgl2 {

using namespace detail;

#if defined(__EMSCRIPTEN__)

namespace {

u32 GlTypeSizeBytesImpl(GLenum type) noexcept {
    switch (type) {
        case GL_FLOAT: return 4;
        case GL_FLOAT_VEC2: return 8;
        case GL_FLOAT_VEC3: return 12;
        case GL_FLOAT_VEC4: return 16;
        case GL_INT: return 4;
        case GL_INT_VEC2: return 8;
        case GL_INT_VEC3: return 12;
        case GL_INT_VEC4: return 16;
        case GL_UNSIGNED_INT: return 4;
        case GL_UNSIGNED_INT_VEC2: return 8;
        case GL_UNSIGNED_INT_VEC3: return 12;
        case GL_UNSIGNED_INT_VEC4: return 16;
        case GL_BOOL: return 4;
        case GL_BOOL_VEC2: return 8;
        case GL_BOOL_VEC3: return 12;
        case GL_BOOL_VEC4: return 16;
        case GL_FLOAT_MAT2: return 16;
        case GL_FLOAT_MAT3: return 48;
        case GL_FLOAT_MAT4: return 64;
        case GL_FLOAT_MAT2x3: return 32;
        case GL_FLOAT_MAT2x4: return 32;
        case GL_FLOAT_MAT3x2: return 32;
        case GL_FLOAT_MAT3x4: return 48;
        case GL_FLOAT_MAT4x2: return 32;
        case GL_FLOAT_MAT4x3: return 48;
        default: return 4;
    }
}

[[nodiscard]] Result<void> FailWith(Impl& impl, ErrorCode code, const char* message,
                                    u32 position = 0) noexcept {
    SetDiag(impl, message);
    return Result<void>::Failure(
            Error{code, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), position});
}

bool IsIntegerVertexFormat(VertexFormat format) noexcept {
    return format == VertexFormat::Uint8x4 || format == VertexFormat::Uint16x2 ||
           format == VertexFormat::Uint16x4 || format == VertexFormat::Uint32;
}

u32 VertexFormatToGlType(VertexFormat format, bool& outNormalized) noexcept {
    outNormalized = false;
    switch (format) {
        case VertexFormat::Float32:
        case VertexFormat::Float32x2:
        case VertexFormat::Float32x3:
        case VertexFormat::Float32x4:
            return static_cast<u32>(GL_FLOAT);
        case VertexFormat::Uint8x4:
            return static_cast<u32>(GL_UNSIGNED_BYTE);
        case VertexFormat::Uint16x2:
        case VertexFormat::Uint16x4:
            return static_cast<u32>(GL_UNSIGNED_SHORT);
        case VertexFormat::Uint32:
            return static_cast<u32>(GL_UNSIGNED_INT);
    }
    return static_cast<u32>(GL_FLOAT);
}

i32 FloatToInt(float value) noexcept {
    return value >= 0.0f ? static_cast<i32>(value + 0.5f) : static_cast<i32>(value - 0.5f);
}

const NormalizedBindGroupEntry* FindBindEntry(const Array<NormalizedBindGroupEntry>& entries,
                                              u32 binding) noexcept {
    for (size_t i = 0; i < entries.Size(); ++i) {
        const NormalizedBindGroupEntry* entry = entries.TryGet(i);
        if (entry != nullptr && entry->binding == binding) {
            return entry;
        }
    }
    return nullptr;
}

[[nodiscard]] Result<void> ResolveAttachmentInfo(const WebGL2Device& device, Impl& impl, TextureViewHandle view,
                                                 bool expectDepth, AttachmentInfo& out) noexcept {
    const Result<TextureHandle> textureResult = device.GetTextureViewTexture(view);
    if (textureResult.IsErr()) {
        return Result<void>::Failure(textureResult.GetError());
    }
    const TextureHandle texture = textureResult.Value();
    const Result<NormalizedTextureViewDesc> viewResult = device.GetTextureViewDesc(view);
    if (viewResult.IsErr()) {
        return Result<void>::Failure(viewResult.GetError());
    }
    const NormalizedTextureViewDesc viewDesc = viewResult.Value();
    const Result<NormalizedTextureDesc> textureDescResult = device.GetTextureDesc(texture);
    if (textureDescResult.IsErr()) {
        return Result<void>::Failure(textureDescResult.GetError());
    }
    const NormalizedTextureDesc textureDesc = textureDescResult.Value();
    if (textureDesc.dimension != TextureDimension::Dim2D || textureDesc.arrayLayers != 1u) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "WebGL2 framebuffer attachments require single-layer 2D textures");
    }
    if (textureDesc.sampleCount != 1u) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "WebGL2 framebuffer attachments require single-sample textures");
    }
    const GlTextureEntry* glTexture = FindByRaw(impl.textures, texture.value);
    if (glTexture == nullptr || glTexture->glTarget != static_cast<u32>(GL_TEXTURE_2D)) {
        return FailWith(impl, ErrorCode::InvalidHandle, "texture has no WebGL2 2D object");
    }
    const bool aspectIsDepth = viewDesc.range.aspect == TextureAspect::Depth ||
                               viewDesc.range.aspect == TextureAspect::Stencil ||
                               viewDesc.range.aspect == TextureAspect::All;
    const bool aspectIsColor = viewDesc.range.aspect == TextureAspect::Color ||
                               viewDesc.range.aspect == TextureAspect::All;
    if (expectDepth) {
        if (!aspectIsDepth || !IsDepthFormat(textureDesc.format)) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "depth attachment view must reference a depth texture aspect");
        }
    } else {
        if (!aspectIsColor || !IsColorFormat(textureDesc.format)) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "color attachment view must reference a color texture aspect");
        }
    }
    const FormatCapabilities caps = device.GetFormatCapabilities(textureDesc.format);
    if (!caps.renderAttachment) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "texture format is not color/depth renderable in WebGL2");
    }
    if (viewDesc.range.baseMipLevel >= textureDesc.mipLevels) {
        return FailWith(impl, ErrorCode::InvalidArgument, "attachment view mip level out of range");
    }
    Extent3D extent;
    if (ComputeMipExtent(textureDesc, viewDesc.range.baseMipLevel, extent).IsErr() || extent.width == 0 ||
        extent.height == 0) {
        return FailWith(impl, ErrorCode::InvalidArgument, "attachment view extent is invalid");
    }
    out.view = view;
    out.texture = texture;
    out.glTexture = glTexture->glTexture;
    out.glTarget = glTexture->glTarget;
    out.glBaseMip = viewDesc.range.baseMipLevel;
    out.format = textureDesc.format;
    out.width = extent.width;
    out.height = extent.height;
    out.depth = IsDepthFormat(textureDesc.format);
    out.stencil = IsStencilFormat(textureDesc.format);
    return Result<void>::Success();
}

Result<u32> EnsureFramebuffer(Impl& impl, const GlFboAttachmentKey& key, const AttachmentInfo* colors,
                              u32 colorCount, const AttachmentInfo* depth) noexcept {
    for (size_t i = 0; i < impl.fbos.Size(); ++i) {
        GlFboEntry* existing = impl.fbos.TryGet(i);
        if (existing != nullptr && existing->key == key) {
            return Result<u32>::Success(existing->glFbo);
        }
    }
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    if (fbo == 0) {
        return Result<u32>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), StringView("glGenFramebuffers failed"), 0});
    }
    const GLuint previous = static_cast<GLuint>(impl.boundFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    for (u32 i = 0; i < colorCount; ++i) {
        glFramebufferTexture2D(GL_FRAMEBUFFER,
                               static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + static_cast<GLint>(i)),
                               static_cast<GLenum>(GL_TEXTURE_2D), static_cast<GLuint>(colors[i].glTexture),
                               static_cast<GLint>(colors[i].glBaseMip));
    }
    if (depth != nullptr) {
        const GLenum attachment = depth->stencil ? static_cast<GLenum>(GL_DEPTH_STENCIL_ATTACHMENT)
                                                 : static_cast<GLenum>(GL_DEPTH_ATTACHMENT);
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, static_cast<GLenum>(GL_TEXTURE_2D),
                               static_cast<GLuint>(depth->glTexture), static_cast<GLint>(depth->glBaseMip));
    }
    if (colorCount > 0) {
        GLenum buffers[4] = {GL_NONE, GL_NONE, GL_NONE, GL_NONE};
        for (u32 i = 0; i < colorCount; ++i) {
            buffers[i] = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + static_cast<GLint>(i));
        }
        glDrawBuffers(static_cast<GLsizei>(colorCount), buffers);
    } else {
        GLenum none = GL_NONE;
        glDrawBuffers(1, &none);
    }
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, previous);
        glDeleteFramebuffers(1, &fbo);
        (void)DrainGlError();
        char message[160];
        snprintf(message, sizeof(message), "WebGL2 framebuffer incomplete (status 0x%04X)",
                 static_cast<u32>(status));
        return FailWith(impl, ErrorCode::InvalidArgument, message).IsErr()
                       ? Result<u32>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"),
                                                    impl.lastDiagnostic.View(), 0})
                       : Result<u32>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                                    StringView("framebuffer creation failed"), 0});
    }
    const u32 errorAfter = DrainGlError();
    if (errorAfter != 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, previous);
        glDeleteFramebuffers(1, &fbo);
        (void)DrainGlError();
        SetDiagGlError(impl, "WebGL2 framebuffer setup failed", errorAfter);
        return Result<u32>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                          impl.lastDiagnostic.View(), 0});
    }
    GlFboEntry entry;
    entry.key = key;
    entry.glFbo = static_cast<u32>(fbo);
    entry.width = colorCount > 0 ? colors[0].width : depth->width;
    entry.height = colorCount > 0 ? colors[0].height : depth->height;
    if (!PushBack(impl.fbos, entry)) {
        glBindFramebuffer(GL_FRAMEBUFFER, previous);
        glDeleteFramebuffers(1, &fbo);
        (void)DrainGlError();
        return Result<u32>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"),
                                          StringView("framebuffer cache allocation failed"), 0});
    }
    glBindFramebuffer(GL_FRAMEBUFFER, previous);
    return Result<u32>::Success(static_cast<u32>(fbo));
}

[[nodiscard]] Result<void> ValidateWebGL2Draw(const WebGL2Device& device, Impl& impl,
                                              const WebGL2ContextInfo& contextInfo, const DrawState& state,
                                              bool indexed, u32 vertexCount, u32 instanceCount,
                                              u32 firstVertex, u32 indexCount, u32 firstIndex,
                                              i32 baseVertex, u32 firstInstance) noexcept {
    (void)vertexCount;
    (void)instanceCount;
    (void)firstVertex;
    if (!state.inPass) {
        return FailWith(impl, ErrorCode::InvalidState, "draw called outside a render pass");
    }
    if (baseVertex != 0 || firstInstance != 0) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "WebGL2 backend requires baseVertex=0 and firstInstance=0");
    }
    const Result<const RenderPipelineInfo*> pipelineInfoResult = device.GetRenderPipelineInfo(state.pipeline);
    if (pipelineInfoResult.IsErr()) {
        return Result<void>::Failure(pipelineInfoResult.GetError());
    }
    const RenderPipelineInfo* pipelineInfo = pipelineInfoResult.Value();
    if (pipelineInfo == nullptr) {
        return FailWith(impl, ErrorCode::InvalidState, "render pipeline info unavailable");
    }
    const GlPipelineEntry* pipeline = FindByRaw(impl.pipelines, state.pipeline.value);
    if (pipeline == nullptr) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline has no linked WebGL2 program");
    }
    if (pipelineInfo->colorTargetCount != state.colorCount) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline color target count does not match pass");
    }
    for (u32 i = 0; i < state.colorCount; ++i) {
        const Format pipelineFormat = *pipelineInfo->colorFormats.TryGet(i);
        if (pipelineFormat != state.colorFormats[i]) {
            return FailWith(impl, ErrorCode::InvalidState, "pipeline color format does not match pass attachment");
        }
    }
    if (pipelineInfo->depthFormat != state.depthFormat) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline depth format does not match pass");
    }
    if (pipeline->blockCount > state.snapshot.uboCount ||
        pipeline->samplerUniformCount > state.snapshot.textureCount) {
        return FailWith(impl, ErrorCode::InvalidState,
                        "pipeline reflection exceeds bind group layout binding count");
    }
    for (u32 i = 0; i < pipeline->blockCount; ++i) {
        if (pipeline->blocks[i].glBindingPoint >= state.snapshot.uboCount) {
            return FailWith(impl, ErrorCode::InvalidState, "uniform block binding point is unassigned");
        }
    }
    for (u32 i = 0; i < state.snapshot.textureCount; ++i) {
        const BindingSnapshot::TextureBinding& binding = state.snapshot.textures[i];
        if (binding.group >= 4 ||
            binding.unit >= static_cast<u32>(contextInfo.maxCombinedTextureImageUnits)) {
            return FailWith(impl, ErrorCode::OutOfCapacity, "texture unit exceeds probed WebGL2 limit");
        }
        const BindGroupHandle group = state.bindGroups[binding.group];
        if (!group.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidState, "required bind group is not bound");
        }
        const Result<const Array<NormalizedBindGroupEntry>*> entriesResult = device.GetBindGroupEntries(group);
        if (entriesResult.IsErr()) {
            return Result<void>::Failure(entriesResult.GetError());
        }
        const NormalizedBindGroupEntry* entry = FindBindEntry(*entriesResult.Value(), binding.binding);
        if (entry == nullptr || entry->resource.kind != BindGroupResource::Kind::TextureView) {
            return FailWith(impl, ErrorCode::InvalidState, "sampled texture bind group entry is missing or wrong type");
        }
        const TextureViewHandle view{entry->resource.handle};
        const Result<TextureHandle> textureHandleResult = device.GetTextureViewTexture(view);
        if (textureHandleResult.IsErr()) {
            return Result<void>::Failure(textureHandleResult.GetError());
        }
        if (FindByRaw(impl.textures, textureHandleResult.Value().value) == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "bound texture view has no WebGL2 texture");
        }
        if (i < state.snapshot.samplerCount) {
            const BindingSnapshot::SamplerBinding& samplerBinding = state.snapshot.samplers[i];
            const BindGroupHandle samplerGroup = state.bindGroups[samplerBinding.group];
            if (!samplerGroup.IsValid()) {
                return FailWith(impl, ErrorCode::InvalidState, "required sampler bind group is not bound");
            }
            const Result<const Array<NormalizedBindGroupEntry>*> samplerEntriesResult =
                    device.GetBindGroupEntries(samplerGroup);
            if (samplerEntriesResult.IsErr()) {
                return Result<void>::Failure(samplerEntriesResult.GetError());
            }
            const NormalizedBindGroupEntry* samplerEntry =
                    FindBindEntry(*samplerEntriesResult.Value(), samplerBinding.binding);
            if (samplerEntry == nullptr || samplerEntry->resource.kind != BindGroupResource::Kind::Sampler) {
                return FailWith(impl, ErrorCode::InvalidState, "sampler bind group entry is missing or wrong type");
            }
            if (FindByRaw(impl.samplers, samplerEntry->resource.handle) == nullptr) {
                return FailWith(impl, ErrorCode::InvalidHandle, "bound sampler has no WebGL2 sampler object");
            }
        }
    }
    for (u32 i = 0; i < state.snapshot.uboCount; ++i) {
        const BindingSnapshot::UboBinding& binding = state.snapshot.ubos[i];
        const BindGroupHandle group = state.bindGroups[binding.group];
        if (!group.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidState, "required uniform buffer bind group is not bound");
        }
        const Result<const Array<NormalizedBindGroupEntry>*> entriesResult = device.GetBindGroupEntries(group);
        if (entriesResult.IsErr()) {
            return Result<void>::Failure(entriesResult.GetError());
        }
        const NormalizedBindGroupEntry* entry = FindBindEntry(*entriesResult.Value(), binding.binding);
        if (entry == nullptr || entry->resource.kind != BindGroupResource::Kind::Buffer) {
            return FailWith(impl, ErrorCode::InvalidState, "uniform buffer bind group entry missing or wrong type");
        }
        const BufferHandle buffer{entry->resource.handle};
        const Result<NormalizedBufferDesc> bufferDescResult = device.GetBufferDesc(buffer);
        if (bufferDescResult.IsErr()) {
            return Result<void>::Failure(bufferDescResult.GetError());
        }
        const u64 bufferSize = bufferDescResult.Value().size;
        const u64 offset = entry->resource.offset;
        const u64 size = entry->resource.size == UINT64_MAX ? (offset <= bufferSize ? bufferSize - offset : 0)
                                                            : entry->resource.size;
        if (offset > bufferSize || size > bufferSize - offset) {
            return FailWith(impl, ErrorCode::InvalidArgument, "uniform buffer binding range exceeds buffer size");
        }
        const u32 alignment = static_cast<u32>(contextInfo.uniformBufferOffsetAlignment);
        if (alignment != 0 && (offset % alignment) != 0) {
            return FailWith(impl, ErrorCode::InvalidAlignment,
                            "uniform buffer binding offset is not aligned to probed UNIFORM_BUFFER_OFFSET_ALIGNMENT");
        }
        for (u32 b = 0; b < pipeline->blockCount; ++b) {
            if (pipeline->blocks[b].glBindingPoint == binding.blockPoint) {
                if (size < pipeline->blocks[b].dataSize) {
                    return FailWith(impl, ErrorCode::InvalidArgument,
                                    "uniform buffer binding size is smaller than reflected block data size");
                }
                if (pipeline->blocks[b].dataSize > device.GetLimits().maxUniformBufferBindingSize) {
                    return FailWith(impl, ErrorCode::OutOfCapacity,
                                    "uniform block data size exceeds probed MAX_UNIFORM_BLOCK_SIZE");
                }
            }
        }
        if (FindByRaw(impl.buffers, buffer.value) == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "uniform buffer has no WebGL2 buffer object");
        }
    }
    bool slotBound[8] = {};
    u64 slotStride[8] = {};
    for (size_t b = 0; b < pipelineInfo->vertexBuffers.Size(); ++b) {
        const NormalizedVertexBuffer* layout = pipelineInfo->vertexBuffers.TryGet(b);
        if (layout == nullptr || layout->slot >= 8) {
            return FailWith(impl, ErrorCode::InvalidArgument, "invalid pipeline vertex buffer slot");
        }
        const DrawState::VertexBinding& bound = state.vertexBuffers[layout->slot];
        if (!bound.bound) {
            return FailWith(impl, ErrorCode::InvalidState, "required vertex buffer slot is not bound");
        }
        const Result<NormalizedBufferDesc> descResult = device.GetBufferDesc(bound.handle);
        if (descResult.IsErr()) {
            return Result<void>::Failure(descResult.GetError());
        }
        if (bound.offset > descResult.Value().size) {
            return FailWith(impl, ErrorCode::InvalidArgument, "vertex buffer binding offset exceeds buffer size");
        }
        if (FindByRaw(impl.buffers, bound.handle.value) == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "vertex buffer has no WebGL2 buffer object");
        }
        slotBound[layout->slot] = true;
        slotStride[layout->slot] = layout->stride;
    }
    for (size_t a = 0; a < pipelineInfo->vertexAttributes.Size(); ++a) {
        const NormalizedVertexAttribute* attribute = pipelineInfo->vertexAttributes.TryGet(a);
        if (attribute == nullptr || attribute->location >= 32u || attribute->bufferSlot >= 8u) {
            return FailWith(impl, ErrorCode::InvalidArgument, "invalid pipeline vertex attribute");
        }
        if (!slotBound[attribute->bufferSlot] || slotStride[attribute->bufferSlot] == 0) {
            return FailWith(impl, ErrorCode::InvalidState, "vertex attribute references an unbound buffer slot");
        }
        if ((pipeline->integerAttribMask & (1u << attribute->location)) != 0u &&
            !IsIntegerVertexFormat(attribute->format)) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "integer shader vertex attribute requires an integer VertexFormat");
        }
    }
    if (indexed) {
        if (!state.index.bound) {
            return FailWith(impl, ErrorCode::InvalidState, "indexed draw requires a bound index buffer");
        }
        const Result<NormalizedBufferDesc> descResult = device.GetBufferDesc(state.index.handle);
        if (descResult.IsErr()) {
            return Result<void>::Failure(descResult.GetError());
        }
        if (FindByRaw(impl.buffers, state.index.handle.value) == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "index buffer has no WebGL2 buffer object");
        }
        const u32 indexSize = state.index.format == IndexFormat::Uint16 ? 2u : 4u;
        const u64 byteOffset = state.index.offset + static_cast<u64>(firstIndex) * indexSize;
        const u64 required = byteOffset + static_cast<u64>(indexCount) * indexSize;
        if (required > descResult.Value().size) {
            return FailWith(impl, ErrorCode::InvalidArgument, "index range exceeds index buffer size");
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> ExecuteWebGL2Draw(WebGL2Device& device, Impl& impl,
                                             const WebGL2ContextInfo& contextInfo, const DrawState& state,
                                             bool indexed, u32 vertexCount, u32 instanceCount,
                                             u32 firstVertex, u32 indexCount, u32 firstIndex,
                                             i32 baseVertex, u32 firstInstance) noexcept {
    if (!state.inPass) {
        return FailWith(impl, ErrorCode::InvalidState, "draw called outside a render pass");
    }
    if (baseVertex != 0 || firstInstance != 0) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "WebGL2 backend requires baseVertex=0 and firstInstance=0");
    }
    const Result<const RenderPipelineInfo*> pipelineInfoResult = device.GetRenderPipelineInfo(state.pipeline);
    if (pipelineInfoResult.IsErr()) {
        return Result<void>::Failure(pipelineInfoResult.GetError());
    }
    const RenderPipelineInfo* pipelineInfo = pipelineInfoResult.Value();
    if (pipelineInfo == nullptr) {
        return FailWith(impl, ErrorCode::InvalidState, "render pipeline info unavailable");
    }
    const GlPipelineEntry* pipeline = FindByRaw(impl.pipelines, state.pipeline.value);
    if (pipeline == nullptr) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline has no linked WebGL2 program");
    }
    if (pipelineInfo->colorTargetCount != state.colorCount) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline color target count does not match pass");
    }
    for (u32 i = 0; i < state.colorCount; ++i) {
        const Format pipelineFormat = *pipelineInfo->colorFormats.TryGet(i);
        if (pipelineFormat != state.colorFormats[i]) {
            return FailWith(impl, ErrorCode::InvalidState, "pipeline color format does not match pass attachment");
        }
    }
    if (pipelineInfo->depthFormat != state.depthFormat) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline depth format does not match pass");
    }
    if (pipeline->blockCount > state.snapshot.uboCount ||
        pipeline->samplerUniformCount > state.snapshot.textureCount) {
        return FailWith(impl, ErrorCode::InvalidState,
                        "pipeline reflection exceeds bind group layout binding count");
    }
    for (u32 i = 0; i < pipeline->blockCount; ++i) {
        if (pipeline->blocks[i].glBindingPoint >= state.snapshot.uboCount) {
            return FailWith(impl, ErrorCode::InvalidState, "uniform block binding point is unassigned");
        }
    }

    // ---- Phase 1: validate and resolve all bindings before touching GL state ----
    struct ResolvedTexture {
        u32 unit = 0;
        u32 glTexture = 0;
        u32 glTarget = 0;
        u32 glSampler = 0;
    };
    ResolvedTexture textures[16];
    for (u32 i = 0; i < state.snapshot.textureCount; ++i) {
        const BindingSnapshot::TextureBinding& binding = state.snapshot.textures[i];
        if (binding.group >= 4 || binding.unit >= static_cast<u32>(contextInfo.maxCombinedTextureImageUnits)) {
            return FailWith(impl, ErrorCode::OutOfCapacity, "texture unit exceeds probed WebGL2 limit");
        }
        const BindGroupHandle group = state.bindGroups[binding.group];
        if (!group.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidState, "required bind group is not bound");
        }
        const Result<const Array<NormalizedBindGroupEntry>*> entriesResult = device.GetBindGroupEntries(group);
        if (entriesResult.IsErr()) {
            return Result<void>::Failure(entriesResult.GetError());
        }
        const Array<NormalizedBindGroupEntry>& entries = *entriesResult.Value();
        const NormalizedBindGroupEntry* entry = FindBindEntry(entries, binding.binding);
        if (entry == nullptr || entry->resource.kind != BindGroupResource::Kind::TextureView) {
            return FailWith(impl, ErrorCode::InvalidState, "sampled texture bind group entry is missing or wrong type");
        }
        const TextureViewHandle view{entry->resource.handle};
        const Result<TextureHandle> textureHandleResult = device.GetTextureViewTexture(view);
        if (textureHandleResult.IsErr()) {
            return Result<void>::Failure(textureHandleResult.GetError());
        }
        const GlTextureEntry* glTexture = FindByRaw(impl.textures, textureHandleResult.Value().value);
        if (glTexture == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "bound texture view has no WebGL2 texture");
        }
        u32 glSampler = 0;
        if (i < state.snapshot.samplerCount) {
            const BindingSnapshot::SamplerBinding& samplerBinding = state.snapshot.samplers[i];
            const BindGroupHandle samplerGroup = state.bindGroups[samplerBinding.group];
            if (!samplerGroup.IsValid()) {
                return FailWith(impl, ErrorCode::InvalidState, "required sampler bind group is not bound");
            }
            const Result<const Array<NormalizedBindGroupEntry>*> samplerEntriesResult =
                    device.GetBindGroupEntries(samplerGroup);
            if (samplerEntriesResult.IsErr()) {
                return Result<void>::Failure(samplerEntriesResult.GetError());
            }
            const NormalizedBindGroupEntry* samplerEntry =
                    FindBindEntry(*samplerEntriesResult.Value(), samplerBinding.binding);
            if (samplerEntry == nullptr || samplerEntry->resource.kind != BindGroupResource::Kind::Sampler) {
                return FailWith(impl, ErrorCode::InvalidState, "sampler bind group entry is missing or wrong type");
            }
            const GlSamplerEntry* glSamplerEntry = FindByRaw(impl.samplers, samplerEntry->resource.handle);
            if (glSamplerEntry == nullptr) {
                return FailWith(impl, ErrorCode::InvalidHandle, "bound sampler has no WebGL2 sampler object");
            }
            glSampler = glSamplerEntry->glSampler;
        }
        textures[i].unit = binding.unit;
        textures[i].glTexture = glTexture->glTexture;
        textures[i].glTarget = glTexture->glTarget;
        textures[i].glSampler = glSampler;
    }

    struct ResolvedUbo {
        u32 blockPoint = 0;
        u32 glBuffer = 0;
        u32 offset = 0;
        u32 size = 0;
    };
    ResolvedUbo ubos[8];
    for (u32 i = 0; i < state.snapshot.uboCount; ++i) {
        const BindingSnapshot::UboBinding& binding = state.snapshot.ubos[i];
        const BindGroupHandle group = state.bindGroups[binding.group];
        if (!group.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidState, "required uniform buffer bind group is not bound");
        }
        const Result<const Array<NormalizedBindGroupEntry>*> entriesResult = device.GetBindGroupEntries(group);
        if (entriesResult.IsErr()) {
            return Result<void>::Failure(entriesResult.GetError());
        }
        const NormalizedBindGroupEntry* entry = FindBindEntry(*entriesResult.Value(), binding.binding);
        if (entry == nullptr || entry->resource.kind != BindGroupResource::Kind::Buffer) {
            return FailWith(impl, ErrorCode::InvalidState, "uniform buffer bind group entry missing or wrong type");
        }
        const BufferHandle buffer{entry->resource.handle};
        const Result<NormalizedBufferDesc> bufferDescResult = device.GetBufferDesc(buffer);
        if (bufferDescResult.IsErr()) {
            return Result<void>::Failure(bufferDescResult.GetError());
        }
        const u64 bufferSize = bufferDescResult.Value().size;
        const u64 offset = entry->resource.offset;
        u64 size = entry->resource.size == UINT64_MAX ? (offset <= bufferSize ? bufferSize - offset : 0)
                                                       : entry->resource.size;
        if (offset > bufferSize || size > bufferSize - offset) {
            return FailWith(impl, ErrorCode::InvalidArgument, "uniform buffer binding range exceeds buffer size");
        }
        const u32 alignment = static_cast<u32>(contextInfo.uniformBufferOffsetAlignment);
        if (alignment != 0 && (offset % alignment) != 0) {
            return FailWith(impl, ErrorCode::InvalidAlignment,
                            "uniform buffer binding offset is not aligned to probed UNIFORM_BUFFER_OFFSET_ALIGNMENT");
        }
        // Validate size against active reflected block size.
        for (u32 b = 0; b < pipeline->blockCount; ++b) {
            if (pipeline->blocks[b].glBindingPoint == binding.blockPoint) {
                if (size < pipeline->blocks[b].dataSize) {
                    return FailWith(impl, ErrorCode::InvalidArgument,
                                    "uniform buffer binding size is smaller than reflected block data size");
                }
                if (pipeline->blocks[b].dataSize > device.GetLimits().maxUniformBufferBindingSize) {
                    return FailWith(impl, ErrorCode::OutOfCapacity,
                                    "uniform block data size exceeds probed MAX_UNIFORM_BLOCK_SIZE");
                }
            }
        }
        const GlBufferEntry* glBuffer = FindByRaw(impl.buffers, buffer.value);
        if (glBuffer == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "uniform buffer has no WebGL2 buffer object");
        }
        ubos[i].blockPoint = binding.blockPoint;
        ubos[i].glBuffer = glBuffer->glBuffer;
        ubos[i].offset = static_cast<u32>(offset);
        ubos[i].size = static_cast<u32>(size);
    }

    struct ResolvedVertexBuffer {
        u32 glBuffer = 0;
        u64 offset = 0;
        u64 stride = 0;
        bool perInstance = false;
    };
    ResolvedVertexBuffer vertexBuffers[8];
    for (size_t b = 0; b < pipelineInfo->vertexBuffers.Size(); ++b) {
        const NormalizedVertexBuffer* layout = pipelineInfo->vertexBuffers.TryGet(b);
        if (layout == nullptr || layout->slot >= 8) {
            return FailWith(impl, ErrorCode::InvalidArgument, "invalid pipeline vertex buffer slot");
        }
        const DrawState::VertexBinding& bound = state.vertexBuffers[layout->slot];
        if (!bound.bound) {
            return FailWith(impl, ErrorCode::InvalidState, "required vertex buffer slot is not bound");
        }
        const Result<NormalizedBufferDesc> descResult = device.GetBufferDesc(bound.handle);
        if (descResult.IsErr()) {
            return Result<void>::Failure(descResult.GetError());
        }
        if (bound.offset > descResult.Value().size) {
            return FailWith(impl, ErrorCode::InvalidArgument, "vertex buffer binding offset exceeds buffer size");
        }
        const GlBufferEntry* glBuffer = FindByRaw(impl.buffers, bound.handle.value);
        if (glBuffer == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "vertex buffer has no WebGL2 buffer object");
        }
        vertexBuffers[layout->slot].glBuffer = glBuffer->glBuffer;
        vertexBuffers[layout->slot].offset = bound.offset;
        vertexBuffers[layout->slot].stride = layout->stride;
        vertexBuffers[layout->slot].perInstance = layout->perInstance;
    }

    u32 indexGlBuffer = 0;
    u32 indexByteOffset = 0;
    u32 indexGlType = 0;
    if (indexed) {
        if (!state.index.bound) {
            return FailWith(impl, ErrorCode::InvalidState, "indexed draw requires a bound index buffer");
        }
        const Result<NormalizedBufferDesc> descResult = device.GetBufferDesc(state.index.handle);
        if (descResult.IsErr()) {
            return Result<void>::Failure(descResult.GetError());
        }
        const GlBufferEntry* glBuffer = FindByRaw(impl.buffers, state.index.handle.value);
        if (glBuffer == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "index buffer has no WebGL2 buffer object");
        }
        const u32 indexSize = state.index.format == IndexFormat::Uint16 ? 2u : 4u;
        indexGlType = state.index.format == IndexFormat::Uint16 ? static_cast<u32>(GL_UNSIGNED_SHORT)
                                                                : static_cast<u32>(GL_UNSIGNED_INT);
        const u64 byteOffset = state.index.offset + static_cast<u64>(firstIndex) * indexSize;
        const u64 required = byteOffset + static_cast<u64>(indexCount) * indexSize;
        if (required > descResult.Value().size) {
            return FailWith(impl, ErrorCode::InvalidArgument, "index range exceeds index buffer size");
        }
        indexGlBuffer = glBuffer->glBuffer;
        indexByteOffset = static_cast<u32>(byteOffset);
    }

    // ---- Phase 2: issue GL calls; all validation happened before this point ----
    if (impl.boundFbo != state.fbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(state.fbo));
        impl.boundFbo = state.fbo;
    }
    ApplyProgram(impl, pipeline->glProgram);
    for (u32 b = 0; b < pipeline->blockCount; ++b) {
        glUniformBlockBinding(static_cast<GLuint>(pipeline->glProgram), pipeline->blocks[b].index,
                              pipeline->blocks[b].glBindingPoint);
    }
    for (u32 i = 0; i < pipeline->samplerUniformCount; ++i) {
        if (i >= state.snapshot.textureCount) {
            return FailWith(impl, ErrorCode::InvalidState, "sampler uniform has no assigned texture unit");
        }
        glUniform1i(pipeline->samplerUniforms[i].location, static_cast<GLint>(state.snapshot.textures[i].unit));
    }
    for (u32 i = 0; i < state.snapshot.uboCount; ++i) {
        glBindBufferRange(GL_UNIFORM_BUFFER, ubos[i].blockPoint, static_cast<GLuint>(ubos[i].glBuffer),
                          static_cast<GLintptr>(ubos[i].offset), static_cast<GLsizeiptr>(ubos[i].size));
    }
    for (u32 i = 0; i < state.snapshot.textureCount; ++i) {
        glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + static_cast<GLint>(textures[i].unit)));
        glBindTexture(static_cast<GLenum>(textures[i].glTarget), static_cast<GLuint>(textures[i].glTexture));
        glBindSampler(textures[i].unit, static_cast<GLuint>(textures[i].glSampler));
    }
    ApplyBlendState(impl, pipeline->blend, pipeline->writeMask);
    ApplyDepthState(impl, *pipeline);
    ApplyCullState(impl, *pipeline);
    const i32 vpX = FloatToInt(state.viewport.x);
    const i32 vpY = FloatToInt(state.viewport.y);
    const i32 vpW = FloatToInt(state.viewport.width);
    const i32 vpH = FloatToInt(state.viewport.height);
    ApplyViewportState(impl, vpX, static_cast<i32>(state.targetHeight) - vpY - vpH, vpW, vpH,
                       state.viewport.minDepth, state.viewport.maxDepth);
    const i32 scY = static_cast<i32>(state.targetHeight) - state.scissor.y - static_cast<i32>(state.scissor.height);
    ApplyScissorState(impl, true, state.scissor.x, scY, static_cast<i32>(state.scissor.width),
                      static_cast<i32>(state.scissor.height));

    glBindVertexArray(static_cast<GLuint>(impl.vao));
    u32 usedMask = 0;
    for (size_t a = 0; a < pipelineInfo->vertexAttributes.Size(); ++a) {
        const NormalizedVertexAttribute* attribute = pipelineInfo->vertexAttributes.TryGet(a);
        if (attribute == nullptr || attribute->location >= 32u || attribute->bufferSlot >= 8u) {
            return FailWith(impl, ErrorCode::InvalidArgument, "invalid pipeline vertex attribute");
        }
        const ResolvedVertexBuffer& vb = vertexBuffers[attribute->bufferSlot];
        if (vb.glBuffer == 0 || vb.stride == 0) {
            return FailWith(impl, ErrorCode::InvalidState, "vertex attribute references an unbound buffer slot");
        }
        bool normalized = false;
        const u32 glType = VertexFormatToGlType(attribute->format, normalized);
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(vb.glBuffer));
        glEnableVertexAttribArray(attribute->location);
        const u64 relativeOffset = vb.offset + attribute->offset;
        if ((pipeline->integerAttribMask & (1u << attribute->location)) != 0u) {
            if (!IsIntegerVertexFormat(attribute->format)) {
                return FailWith(impl, ErrorCode::InvalidArgument,
                                "integer shader vertex attribute requires an integer VertexFormat");
            }
            glVertexAttribIPointer(attribute->location,
                                   static_cast<GLint>(VertexFormatComponentCount(attribute->format)), glType,
                                   static_cast<GLsizei>(vb.stride),
                                   reinterpret_cast<const void*>(static_cast<uintptr_t>(relativeOffset)));
        } else {
            glVertexAttribPointer(attribute->location,
                                  static_cast<GLint>(VertexFormatComponentCount(attribute->format)), glType,
                                  normalized ? GL_TRUE : GL_FALSE, static_cast<GLsizei>(vb.stride),
                                  reinterpret_cast<const void*>(static_cast<uintptr_t>(relativeOffset)));
        }
        // Always write the divisor explicitly so switching back from an
        // instanced pipeline to a non-instanced one clears stale divisors to 0.
        glVertexAttribDivisor(attribute->location, vb.perInstance ? 1u : 0u);
        usedMask |= (1u << attribute->location);
    }
    for (u32 location = 0; location < 32u; ++location) {
        const u32 bit = 1u << location;
        if ((impl.enabledAttribMask & bit) != 0u && (usedMask & bit) == 0u) {
            glDisableVertexAttribArray(location);
            glVertexAttribDivisor(location, 0u);
        }
    }
    impl.enabledAttribMask = usedMask;

    if (indexed) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(indexGlBuffer));
        glDrawElementsInstanced(static_cast<GLenum>(pipeline->topology), static_cast<GLsizei>(indexCount),
                                static_cast<GLenum>(indexGlType),
                                reinterpret_cast<const void*>(static_cast<uintptr_t>(indexByteOffset)),
                                static_cast<GLsizei>(instanceCount));
    } else {
        glDrawArraysInstanced(static_cast<GLenum>(pipeline->topology), static_cast<GLint>(firstVertex),
                              static_cast<GLsizei>(vertexCount), static_cast<GLsizei>(instanceCount));
    }
    ++impl.syncStats.nativeDrawCalls;
    if (impl.enableValidation) {
        const u32 error = DrainGlError();
        if (error != 0) {
            if (impl.lastGlError == 0) {
                impl.lastGlError = error;
            }
            SetDiagGlError(impl, "WebGL2 draw call failed", error);
            return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                               impl.lastDiagnostic.View(), 0});
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> GlGetBufferRange(Impl& impl, u32 glBuffer, u64 offset, u64 size,
                                            u8* destination) noexcept {
    if (offset > 0x7FFFFFFFull || size > 0x7FFFFFFFull) {
        return FailWith(impl, ErrorCode::OutOfCapacity, "buffer readback range exceeds JavaScript integer range");
    }
    glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(glBuffer));
    EM_ASM({
        GLctx.getBufferSubData($0, $1, HEAPU8, $2, $3);
    }, static_cast<int>(GL_COPY_READ_BUFFER), static_cast<int>(offset),
       static_cast<int>(reinterpret_cast<uintptr_t>(destination)), static_cast<int>(size));
    const u32 error = DrainGlError();
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 buffer readback failed", error);
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                           impl.lastDiagnostic.View(), 0});
    }
    return Result<void>::Success();
}

void FlipRowsTopLeft(u8* pixels, u32 width, u32 height, u32 bytesPerPixel) noexcept {
    const size_t rowBytes = static_cast<size_t>(width) * bytesPerPixel;
    u8 temporary[4];
    if (bytesPerPixel > sizeof(temporary)) {
        return;
    }
    for (u32 y = 0; y < height / 2u; ++y) {
        u8* rowA = pixels + static_cast<size_t>(y) * rowBytes;
        u8* rowB = pixels + static_cast<size_t>(height - 1u - y) * rowBytes;
        for (size_t x = 0; x < rowBytes; x += bytesPerPixel) {
            for (u32 b = 0; b < bytesPerPixel; ++b) {
                temporary[b] = rowA[x + b];
            }
            for (u32 b = 0; b < bytesPerPixel; ++b) {
                rowA[x + b] = rowB[x + b];
            }
            for (u32 b = 0; b < bytesPerPixel; ++b) {
                rowB[x + b] = temporary[b];
            }
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Submission and command translation
// ---------------------------------------------------------------------------

Result<SubmissionToken> WebGL2Device::Submit(const CommandBuffer& commandBuffer) {
    // Direct RHI users can submit without a frame loop. Retire the signaled prefix
    // before preflight, then let the checks below reject context or sync failures.
    if (m_impl != nullptr && !m_impl->inFlightSyncs.IsEmpty()) {
        Poll();
    }
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SubmissionToken>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost || IsContextLost()) {
        if (m_impl != nullptr && IsContextLost()) {
            m_impl->contextLost = true;
            m_contextInfo.contextLost = true;
            ClearGlMapsWithoutDelete(*m_impl);
            MarkDeviceLost(ErrorCode::DeviceLost);
        }
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), StringView("WebGL2 context is unavailable"), 0});
    }
    Impl& impl = *m_impl;
    if (impl.syncFaulted) {
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"),
                      StringView("WebGL2 sync queue is isolated after previous sync failure"), 0});
    }

    // Phase 1: Shared front-end pre-flight (stream integrity, all handles &
    // transitive dependencies, invalidated target checks, double-send guard, token capacity).
    SubmissionToken candidateToken{};
    const Result<void> prepared = PrepareSubmission(commandBuffer, candidateToken);
    if (prepared.IsErr()) {
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }

    // Reserve in-flight fence record BEFORE issuing any native GL command.
    if (impl.inFlightSyncs.Size() >= kMaxWebGL2InFlightSyncs) {
        SetDiag(impl, "WebGL2 in-flight fence queue capacity exceeded");
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
    }
    if (impl.inFlightSyncs.Size() >= impl.inFlightSyncs.Capacity()) {
        const size_t nextCap = impl.inFlightSyncs.Capacity() == 0 ? 32u : impl.inFlightSyncs.Capacity() * 2u;
        const size_t clamped = nextCap > kMaxWebGL2InFlightSyncs ? kMaxWebGL2InFlightSyncs : nextCap;
        if (!impl.inFlightSyncs.Reserve(clamped)) {
            SetDiag(impl, "WebGL2 in-flight fence queue allocation failed");
            return Result<SubmissionToken>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
        }
    }

    // Phase 2: Backend zero-GL-mutation dry-run validation across the entire command stream.
    const Result<void> validated = ValidateCommandBuffer(commandBuffer);
    if (validated.IsErr()) {
        return Result<SubmissionToken>::Failure(validated.GetError());
    }

    // Phase 3: Issue native GL commands.
    bool issuedNativeCommands = false;
    u32 executedCommands = 0;
    const Result<void> executed = ExecuteCommandBuffer(commandBuffer, issuedNativeCommands, executedCommands);
    if (executed.IsErr()) {
        if (issuedNativeCommands) {
            MarkPartialExecutionFailure(commandBuffer, executedCommands);
        }
        return Result<SubmissionToken>::Failure(executed.GetError());
    }

    // Phase 4: Append GPU fenceSync + flush; do NOT advance completion value here.
    GLsync sync = nullptr;
    if (impl.failNextFenceCreate) {
        impl.failNextFenceCreate = false;
    } else {
        sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (sync != nullptr) {
            glFlush();
        }
    }
    const u32 fenceError = DrainGlError();
    if (sync == nullptr || fenceError != 0 || IsContextLost()) {
        if (sync != nullptr && !IsContextLost()) {
            glDeleteSync(sync);
        }
        impl.syncFaulted = true;
        impl.syncStats.syncFaulted = true;
        ++impl.syncStats.fenceWaitFailures;
        if (issuedNativeCommands) {
            MarkPartialExecutionFailure(commandBuffer, commandBuffer.CommandCount());
        }
        if (fenceError == kGlContextLostWebgl || fenceError == kGlContextLostKhr || IsContextLost()) {
            impl.contextLost = true;
            m_contextInfo.contextLost = true;
            ClearGlMapsWithoutDelete(impl);
            MarkDeviceLost(ErrorCode::DeviceLost);
            SetDiagGlError(impl, "WebGL2 context lost creating submission fenceSync", fenceError);
            return Result<SubmissionToken>::Failure(
                    Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
        }
        SetDiagGlError(impl, "WebGL2 glFenceSync failed; in-flight region isolated", fenceError);
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
    }

    GlInFlightSync record;
    record.submissionValue = candidateToken.value;
    record.epoch = candidateToken.epoch;
    record.sync = static_cast<void*>(sync);
    (void)impl.inFlightSyncs.TryPushBack(record);
    ++impl.syncStats.fencesCreated;
    impl.syncStats.inFlightBatches = impl.inFlightSyncs.Size();

    // Phase 5: Publish monotonic same-epoch submission token (still in flight until Poll/WaitIdle).
    const SubmissionToken token = PublishSubmission(commandBuffer, candidateToken);
    return Result<SubmissionToken>::Success(token);
}

void WebGL2Device::Poll() noexcept {
    if (!m_initialized || IsLost() || m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost ||
        m_impl->syncFaulted) {
        return;
    }
    Impl& impl = *m_impl;
    if (IsContextLost()) {
        impl.contextLost = true;
        m_contextInfo.contextLost = true;
        ClearGlMapsWithoutDelete(impl);
        MarkDeviceLost(ErrorCode::DeviceLost);
        return;
    }
    size_t completedPrefix = 0;
    while (completedPrefix < impl.inFlightSyncs.Size()) {
        const GlInFlightSync& head = *impl.inFlightSyncs.TryGet(completedPrefix);
        if (head.epoch != m_epoch || head.sync == nullptr) {
            impl.syncFaulted = true;
            impl.syncStats.syncFaulted = true;
            ++impl.syncStats.fenceWaitFailures;
            SetDiag(impl, "WebGL2 in-flight fence entry has mismatched epoch or null sync");
            break;
        }
        GLenum status = GL_TIMEOUT_EXPIRED;
        if (impl.forcedFenceTimeoutPolls > 0u) {
            --impl.forcedFenceTimeoutPolls;
            status = GL_TIMEOUT_EXPIRED;
        } else if (impl.failNextFenceWait) {
            impl.failNextFenceWait = false;
            status = GL_WAIT_FAILED;
        } else {
            status = glClientWaitSync(static_cast<GLsync>(head.sync), 0, 0);
        }
        if (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED) {
            glDeleteSync(static_cast<GLsync>(head.sync));
            ++impl.syncStats.fencesSignaled;
            ++impl.syncStats.fencesDeleted;
            if (head.submissionValue > CompletedSubmissionValue()) {
                SetCompletedSubmissionValue(head.submissionValue);
            }
            ++completedPrefix;
            continue;
        }
        if (status == GL_TIMEOUT_EXPIRED) {
            ++impl.syncStats.fenceTimeouts;
            break;
        }
        impl.syncFaulted = true;
        impl.syncStats.syncFaulted = true;
        ++impl.syncStats.fenceWaitFailures;
        const u32 glErr = DrainGlError();
        if (glErr == kGlContextLostWebgl || glErr == kGlContextLostKhr || IsContextLost()) {
            impl.contextLost = true;
            m_contextInfo.contextLost = true;
            ClearGlMapsWithoutDelete(impl);
            MarkDeviceLost(ErrorCode::DeviceLost);
            SetDiagGlError(impl, "WebGL2 context lost while polling fenceSync", glErr);
        } else {
            SetDiagGlError(impl, "WebGL2 clientWaitSync failed; in-flight region isolated", glErr);
        }
        break;
    }
    if (completedPrefix > 0u) {
        const size_t remaining = impl.inFlightSyncs.Size() - completedPrefix;
        for (size_t i = 0; i < remaining; ++i) {
            *impl.inFlightSyncs.TryGet(i) = *impl.inFlightSyncs.TryGet(i + completedPrefix);
        }
        for (size_t i = 0; i < completedPrefix; ++i) {
            impl.inFlightSyncs.PopBack();
        }
    }
    impl.syncStats.inFlightBatches = impl.inFlightSyncs.Size();
    if (!impl.syncFaulted && !IsLost()) {
        CollectGarbage();
    }
}

Result<void> WebGL2Device::WaitIdle() {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost) {
        return Result<void>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), StringView("WebGL2 context is unavailable"), 0});
    }
    Impl& impl = *m_impl;
    if (impl.syncFaulted) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"),
                      StringView("WebGL2 sync queue is isolated after previous sync failure"), 0});
    }
    impl.forcedFenceTimeoutPolls = 0u;
    if (!impl.inFlightSyncs.IsEmpty()) {
        glFinish();
        const u32 error = DrainGlError();
        if (error == kGlContextLostWebgl || error == kGlContextLostKhr || IsContextLost()) {
            impl.contextLost = true;
            m_contextInfo.contextLost = true;
            ClearGlMapsWithoutDelete(impl);
            MarkDeviceLost(ErrorCode::DeviceLost);
            SetDiagGlError(impl, "WebGL2 context lost during WaitIdle", error);
            return Result<void>::Failure(
                    Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
        }
        if (error != 0) {
            impl.syncFaulted = true;
            impl.syncStats.syncFaulted = true;
            SetDiagGlError(impl, "WebGL2 WaitIdle glFinish failed", error);
            return Result<void>::Failure(
                    Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
        }
        for (size_t i = 0; i < impl.inFlightSyncs.Size(); ++i) {
            GlInFlightSync* entry = impl.inFlightSyncs.TryGet(i);
            if (entry != nullptr && entry->sync != nullptr) {
                glDeleteSync(static_cast<GLsync>(entry->sync));
                ++impl.syncStats.fencesSignaled;
                ++impl.syncStats.fencesDeleted;
            }
        }
        impl.inFlightSyncs.Clear();
        impl.syncStats.inFlightBatches = 0u;
    }
    SetCompletedSubmissionValue(LastSubmittedToken().value);
    CollectGarbage();
    return Result<void>::Success();
}

Result<void> WebGL2Device::ValidateCommandBuffer(const CommandBuffer& commandBuffer) const noexcept {
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost) {
        return Result<void>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), StringView("WebGL2 context is unavailable"), 0});
    }
    Impl& impl = *m_impl;

    auto fail = [&](ErrorCode code, const char* message, u32 position = 0) -> Result<void> {
        return FailWith(impl, code, message, position);
    };

    auto buildSnapshot = [&](PipelineLayoutHandle layoutHandle, BindingSnapshot& snapshot) -> Result<void> {
        snapshot = BindingSnapshot{};
        ErrorCode code = ErrorCode::Ok;
        const PipelineLayoutRecord* layoutRecord = m_pipelineLayouts.Find(layoutHandle, code);
        if (layoutRecord == nullptr) {
            return fail(code, "pipeline layout handle is stale or invalid");
        }
        if (layoutRecord->layouts.Size() > 4u) {
            return fail(ErrorCode::OutOfCapacity, "pipeline layout exposes more than four bind groups");
        }
        snapshot.groupCount = static_cast<u32>(layoutRecord->layouts.Size());
        u32 groupTextureBase = 0;
        u32 uboCount = 0;
        for (size_t g = 0; g < layoutRecord->layouts.Size(); ++g) {
            const BindGroupLayoutHandle layout = *layoutRecord->layouts.TryGet(g);
            snapshot.groupLayouts[g] = layout;
            const BindGroupLayoutRecord* bindingLayout = m_bindGroupLayouts.Find(layout, code);
            if (bindingLayout == nullptr) {
                return fail(code, "bind group layout record is invalid");
            }
            if (bindingLayout->remap.bindings.Size() != bindingLayout->desc.entries.Size()) {
                return fail(ErrorCode::InvalidState, "bind group layout remap is inconsistent");
            }
            for (size_t i = 0; i < bindingLayout->remap.bindings.Size(); ++i) {
                const RemapBinding* remapBinding = bindingLayout->remap.bindings.TryGet(i);
                const BindingLayoutEntry* layoutEntry = bindingLayout->desc.entries.TryGet(i);
                if (remapBinding == nullptr || layoutEntry == nullptr) {
                    return fail(ErrorCode::InternalError, "bind group layout entry lookup failed");
                }
                if (snapshot.entryCount >= 32u) {
                    return fail(ErrorCode::OutOfCapacity, "bind group layout entry table overflow");
                }
                BindingSnapshot::Entry entry;
                entry.group = static_cast<u32>(g);
                entry.binding = remapBinding->binding;
                entry.type = remapBinding->type;
                entry.count = remapBinding->count;
                if (remapBinding->type == BindingType::UniformBuffer) {
                    if (remapBinding->count != 1u) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 backend does not support uniform buffer arrays");
                    }
                    if (snapshot.uboCount >= 8u) {
                        return fail(ErrorCode::OutOfCapacity, "uniform buffer binding table overflow");
                    }
                    BindingSnapshot::UboBinding ubo;
                    ubo.group = static_cast<u32>(g);
                    ubo.binding = remapBinding->binding;
                    ubo.blockPoint = uboCount;
                    snapshot.ubos[snapshot.uboCount++] = ubo;
                    entry.uniformBlock = uboCount;
                    ++uboCount;
                } else if (remapBinding->type == BindingType::SampledTexture) {
                    if (remapBinding->count != 1u) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 backend does not support sampled texture arrays");
                    }
                    const u32 unit = groupTextureBase + remapBinding->textureUnit;
                    if (unit >= static_cast<u32>(m_contextInfo.maxCombinedTextureImageUnits)) {
                        return fail(ErrorCode::OutOfCapacity,
                                    "sampled texture unit exceeds probed MAX_COMBINED_TEXTURE_IMAGE_UNITS");
                    }
                    if (snapshot.textureCount >= 16u) {
                        return fail(ErrorCode::OutOfCapacity, "sampled texture binding table overflow");
                    }
                    BindingSnapshot::TextureBinding texture;
                    texture.group = static_cast<u32>(g);
                    texture.binding = remapBinding->binding;
                    texture.unit = unit;
                    snapshot.textures[snapshot.textureCount++] = texture;
                    entry.textureUnit = unit;
                } else if (remapBinding->type == BindingType::Sampler) {
                    if (remapBinding->count != 1u) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 backend does not support sampler arrays");
                    }
                    if (snapshot.samplerCount >= 16u) {
                        return fail(ErrorCode::OutOfCapacity, "sampler binding table overflow");
                    }
                    BindingSnapshot::SamplerBinding sampler;
                    sampler.group = static_cast<u32>(g);
                    sampler.binding = remapBinding->binding;
                    sampler.unit = 0;
                    snapshot.samplers[snapshot.samplerCount++] = sampler;
                } else {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "binding type is unavailable in the WebGL2 Tier0 backend");
                }
                snapshot.entries[snapshot.entryCount++] = entry;
            }
            groupTextureBase += bindingLayout->remap.textureUnitsUsed;
        }
        if (snapshot.textureCount > static_cast<u32>(m_contextInfo.maxTextureImageUnits) ||
            snapshot.textureCount > m_caps.limits.maxSampledTexturesPerShaderStage) {
            return fail(ErrorCode::OutOfCapacity,
                        "sampled texture count exceeds probed per-stage WebGL2 texture unit limit");
        }
        if (snapshot.samplerCount > snapshot.textureCount) {
            return fail(ErrorCode::InvalidState, "sampler bindings exceed sampled texture bindings");
        }
        for (u32 i = 0; i < snapshot.samplerCount; ++i) {
            snapshot.samplers[i].unit = snapshot.textures[i].unit;
        }
        if (snapshot.uboCount > static_cast<u32>(m_contextInfo.maxUniformBufferBindings)) {
            return fail(ErrorCode::OutOfCapacity,
                        "uniform buffer bindings exceed probed MAX_UNIFORM_BUFFER_BINDINGS");
        }
        return Result<void>::Success();
    };

    DrawState state;
    CommandStreamReader reader(commandBuffer.Bytes());
    CommandRecordView record;
    while (reader.Next(record)) {
        switch (record.op) {
            case CommandOp::BeginRenderPass: {
                const CommandBeginRenderPassPayload* payload = record.TryAs<CommandBeginRenderPassPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed BeginRenderPass payload");
                }
                if (state.inPass) {
                    return fail(ErrorCode::InvalidState, "nested render pass in command buffer");
                }
                if (payload->colorCount > kMaxRenderPassColorAttachments) {
                    return fail(ErrorCode::OutOfCapacity, "render pass color attachment count exceeds limit");
                }
                WebGL2FramebufferDesc framebufferDesc;
                framebufferDesc.colorCount = payload->colorCount;
                AttachmentInfo colorInfos[4];
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    if (payload->colorAttachments[i].resolveTarget.IsValid()) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 Tier0 backend does not support multisample resolve targets");
                    }
                    framebufferDesc.colorViews[i] = payload->colorAttachments[i].view;
                }
                if (payload->hasDepth != 0) {
                    framebufferDesc.depthView = payload->depthAttachment.view;
                }
                const Result<void> valid = ValidateFramebufferAttachments(framebufferDesc);
                if (valid.IsErr()) {
                    return valid;
                }
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const Result<void> resolved =
                            ResolveAttachmentInfo(*this, impl, framebufferDesc.colorViews[i], false, colorInfos[i]);
                    if (resolved.IsErr()) {
                        return resolved;
                    }
                }
                AttachmentInfo depthInfo;
                if (payload->hasDepth != 0) {
                    const Result<void> resolved =
                            ResolveAttachmentInfo(*this, impl, framebufferDesc.depthView, true, depthInfo);
                    if (resolved.IsErr()) {
                        return resolved;
                    }
                }
                state = DrawState{};
                state.inPass = true;
                state.colorCount = payload->colorCount;
                if (payload->colorCount > 0) {
                    state.targetWidth = colorInfos[0].width;
                    state.targetHeight = colorInfos[0].height;
                    for (u32 i = 0; i < payload->colorCount; ++i) {
                        state.colorFormats[i] = colorInfos[i].format;
                    }
                } else {
                    state.targetWidth = depthInfo.width;
                    state.targetHeight = depthInfo.height;
                }
                state.depthFormat = payload->hasDepth != 0 ? depthInfo.format : Format::Undefined;
                break;
            }
            case CommandOp::EndRenderPass: {
                if (!state.inPass) {
                    return fail(ErrorCode::InvalidState, "EndRenderPass without an active render pass");
                }
                state.inPass = false;
                break;
            }
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = record.TryAs<CommandSetPipelinePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetPipeline payload");
                }
                ErrorCode code = ErrorCode::Ok;
                const RenderPipelineRecord* pipelineRecord = m_pipelines.Find(payload->pipeline, code);
                if (pipelineRecord == nullptr) {
                    return fail(code, "render pipeline handle is stale or invalid");
                }
                if (FindByRaw(impl.pipelines, payload->pipeline.value) == nullptr) {
                    return fail(ErrorCode::InvalidState, "pipeline has no linked WebGL2 program");
                }
                const Result<void> snapshotResult = buildSnapshot(pipelineRecord->info.layout, state.snapshot);
                if (snapshotResult.IsErr()) {
                    return snapshotResult;
                }
                state.pipeline = payload->pipeline;
                for (u32 g = 0; g < state.snapshot.groupCount; ++g) {
                    state.bindGroups[g] = BindGroupHandle{};
                }
                break;
            }
            case CommandOp::SetBindGroup: {
                const CommandSetBindGroupPayload* payload = record.TryAs<CommandSetBindGroupPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetBindGroup payload");
                }
                if (payload->dynamicOffsetCount != 0) {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "WebGL2 Tier0 backend does not support dynamic offsets");
                }
                if (payload->group >= 4u) {
                    return fail(ErrorCode::OutOfCapacity, "bind group index exceeds WebGL2 backend table");
                }
                ErrorCode code = ErrorCode::Ok;
                const BindGroupRecord* bindGroupRecord = m_bindGroups.Find(payload->bindGroup, code);
                if (bindGroupRecord == nullptr) {
                    return fail(code, "bind group handle is stale or invalid");
                }
                if (bindGroupRecord->group != payload->group) {
                    return fail(ErrorCode::InvalidArgument, "bind group index does not match pipeline layout group");
                }
                state.bindGroups[payload->group] = payload->bindGroup;
                break;
            }
            case CommandOp::SetVertexBuffer: {
                const CommandSetVertexBufferPayload* payload = record.TryAs<CommandSetVertexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetVertexBuffer payload");
                }
                if (payload->slot >= 8u) {
                    return fail(ErrorCode::OutOfCapacity, "vertex buffer slot exceeds WebGL2 backend table");
                }
                const Result<NormalizedBufferDesc> desc = GetBufferDesc(payload->buffer);
                if (desc.IsErr()) {
                    return Result<void>::Failure(desc.GetError());
                }
                if (payload->offset > desc.Value().size) {
                    return fail(ErrorCode::InvalidArgument, "vertex buffer binding offset exceeds buffer size");
                }
                state.vertexBuffers[payload->slot].handle = payload->buffer;
                state.vertexBuffers[payload->slot].offset = payload->offset;
                state.vertexBuffers[payload->slot].bound = true;
                break;
            }
            case CommandOp::SetIndexBuffer: {
                const CommandSetIndexBufferPayload* payload = record.TryAs<CommandSetIndexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetIndexBuffer payload");
                }
                const Result<NormalizedBufferDesc> desc = GetBufferDesc(payload->buffer);
                if (desc.IsErr()) {
                    return Result<void>::Failure(desc.GetError());
                }
                if (payload->offset > desc.Value().size) {
                    return fail(ErrorCode::InvalidArgument, "index buffer binding offset exceeds buffer size");
                }
                state.index.handle = payload->buffer;
                state.index.offset = payload->offset;
                state.index.format = payload->format;
                state.index.bound = true;
                break;
            }
            case CommandOp::SetViewport:
                if (record.TryAs<CommandSetViewportPayload>() == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetViewport payload");
                }
                break;
            case CommandOp::SetScissor:
                if (record.TryAs<CommandSetScissorPayload>() == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetScissor payload");
                }
                break;
            case CommandOp::Draw: {
                const CommandDrawPayload* payload = record.TryAs<CommandDrawPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed Draw payload");
                }
                const Result<void> ok = ValidateWebGL2Draw(*this, impl, m_contextInfo, state, false,
                                                           payload->vertexCount,
                                                           payload->instanceCount, payload->firstVertex, 0, 0, 0, 0);
                if (ok.IsErr()) {
                    return ok;
                }
                break;
            }
            case CommandOp::DrawIndexed: {
                const CommandDrawIndexedPayload* payload = record.TryAs<CommandDrawIndexedPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed DrawIndexed payload");
                }
                const Result<void> ok =
                        ValidateWebGL2Draw(*this, impl, m_contextInfo, state, true,
                                           0, payload->instanceCount, 0, payload->indexCount,
                                           payload->firstIndex, payload->baseVertex, payload->firstInstance);
                if (ok.IsErr()) {
                    return ok;
                }
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = record.TryAs<CommandCopyBufferToBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToBuffer payload");
                }
                if (FindByRaw(impl.buffers, payload->source.value) == nullptr ||
                    FindByRaw(impl.buffers, payload->destination.value) == nullptr) {
                    return fail(ErrorCode::InvalidHandle, "copy buffer handle has no WebGL2 buffer object");
                }
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = record.TryAs<CommandCopyBufferToTexturePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToTexture payload");
                }
                const Result<NormalizedTextureDesc> textureDescResult = GetTextureDesc(payload->texture);
                if (textureDescResult.IsErr()) {
                    return Result<void>::Failure(textureDescResult.GetError());
                }
                GlFormatMapping textureMapping;
                if (!MapGlFormat(textureDescResult.Value().format, textureMapping) ||
                    textureMapping.bytesPerPixel == 0 || textureMapping.depth) {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "buffer-to-texture copy requires an uncompressed mapped color format");
                }
                const u32 tightRow = payload->extent.width * textureMapping.bytesPerPixel;
                const u32 bytesPerRow = payload->bytesPerRow == 0 ? tightRow : payload->bytesPerRow;
                const u32 rowsPerImage = payload->rowsPerImage == 0 ? payload->extent.height : payload->rowsPerImage;
                if (bytesPerRow < tightRow || rowsPerImage < payload->extent.height || payload->extent.depth != 1u ||
                    payload->extent.width == 0 || payload->extent.height == 0) {
                    return fail(ErrorCode::InvalidArgument, "buffer-to-texture copy layout is invalid");
                }
                const u64 requiredBytes = (static_cast<u64>(payload->extent.height) - 1u) * bytesPerRow + tightRow;
                const Result<NormalizedBufferDesc> bufferDescResult = GetBufferDesc(payload->buffer);
                if (bufferDescResult.IsErr()) {
                    return Result<void>::Failure(bufferDescResult.GetError());
                }
                if (payload->bufferOffset > bufferDescResult.Value().size ||
                    requiredBytes > bufferDescResult.Value().size - payload->bufferOffset) {
                    return fail(ErrorCode::InvalidArgument, "buffer-to-texture copy exceeds source buffer size");
                }
                if (FindByRaw(impl.buffers, payload->buffer.value) == nullptr ||
                    FindByRaw(impl.textures, payload->texture.value) == nullptr) {
                    return fail(ErrorCode::InvalidHandle, "copy source buffer or texture has no WebGL2 object");
                }
                break;
            }
            default:
                return fail(ErrorCode::InternalError, "unknown command op in command buffer");
        }
    }
    if (state.inPass) {
        return fail(ErrorCode::InvalidState, "command buffer ended inside an open render pass");
    }
    return Result<void>::Success();
}

Result<void> WebGL2Device::ExecuteCommandBuffer(const CommandBuffer& commandBuffer, bool& outIssuedNativeCommands,
                                                u32& outExecutedCommands) noexcept {
    outIssuedNativeCommands = false;
    outExecutedCommands = 0u;
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost) {
        return Result<void>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), StringView("WebGL2 context is unavailable"), 0});
    }
    Impl& impl = *m_impl;

    auto fail = [&](ErrorCode code, const char* message, u32 position = 0) -> Result<void> {
        return FailWith(impl, code, message, position);
    };

    auto buildSnapshot = [&](PipelineLayoutHandle layoutHandle, BindingSnapshot& snapshot) -> Result<void> {
        snapshot = BindingSnapshot{};
        ErrorCode code = ErrorCode::Ok;
        const PipelineLayoutRecord* layoutRecord = m_pipelineLayouts.Find(layoutHandle, code);
        if (layoutRecord == nullptr) {
            return fail(code, "pipeline layout handle is stale or invalid");
        }
        if (layoutRecord->layouts.Size() > 4u) {
            return fail(ErrorCode::OutOfCapacity, "pipeline layout exposes more than four bind groups");
        }
        snapshot.groupCount = static_cast<u32>(layoutRecord->layouts.Size());
        u32 groupTextureBase = 0;
        u32 uboCount = 0;
        for (size_t g = 0; g < layoutRecord->layouts.Size(); ++g) {
            const BindGroupLayoutHandle layout = *layoutRecord->layouts.TryGet(g);
            snapshot.groupLayouts[g] = layout;
            const BindGroupLayoutRecord* bindingLayout = m_bindGroupLayouts.Find(layout, code);
            if (bindingLayout == nullptr) {
                return fail(code, "bind group layout record is invalid");
            }
            if (bindingLayout->remap.bindings.Size() != bindingLayout->desc.entries.Size()) {
                return fail(ErrorCode::InvalidState, "bind group layout remap is inconsistent");
            }
            for (size_t i = 0; i < bindingLayout->remap.bindings.Size(); ++i) {
                const RemapBinding* remapBinding = bindingLayout->remap.bindings.TryGet(i);
                const BindingLayoutEntry* layoutEntry = bindingLayout->desc.entries.TryGet(i);
                if (remapBinding == nullptr || layoutEntry == nullptr) {
                    return fail(ErrorCode::InternalError, "bind group layout entry lookup failed");
                }
                if (snapshot.entryCount >= 32u) {
                    return fail(ErrorCode::OutOfCapacity, "bind group layout entry table overflow");
                }
                BindingSnapshot::Entry entry;
                entry.group = static_cast<u32>(g);
                entry.binding = remapBinding->binding;
                entry.type = remapBinding->type;
                entry.count = remapBinding->count;
                if (remapBinding->type == BindingType::UniformBuffer) {
                    if (remapBinding->count != 1u) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 backend does not support uniform buffer arrays");
                    }
                    if (snapshot.uboCount >= 8u) {
                        return fail(ErrorCode::OutOfCapacity, "uniform buffer binding table overflow");
                    }
                    BindingSnapshot::UboBinding ubo;
                    ubo.group = static_cast<u32>(g);
                    ubo.binding = remapBinding->binding;
                    ubo.blockPoint = uboCount;
                    snapshot.ubos[snapshot.uboCount++] = ubo;
                    entry.uniformBlock = uboCount;
                    ++uboCount;
                } else if (remapBinding->type == BindingType::SampledTexture) {
                    if (remapBinding->count != 1u) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 backend does not support sampled texture arrays");
                    }
                    const u32 unit = groupTextureBase + remapBinding->textureUnit;
                    if (unit >= static_cast<u32>(m_contextInfo.maxCombinedTextureImageUnits)) {
                        return fail(ErrorCode::OutOfCapacity,
                                    "sampled texture unit exceeds probed MAX_COMBINED_TEXTURE_IMAGE_UNITS");
                    }
                    if (snapshot.textureCount >= 16u) {
                        return fail(ErrorCode::OutOfCapacity, "sampled texture binding table overflow");
                    }
                    BindingSnapshot::TextureBinding texture;
                    texture.group = static_cast<u32>(g);
                    texture.binding = remapBinding->binding;
                    texture.unit = unit;
                    snapshot.textures[snapshot.textureCount++] = texture;
                    entry.textureUnit = unit;
                } else if (remapBinding->type == BindingType::Sampler) {
                    if (remapBinding->count != 1u) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 backend does not support sampler arrays");
                    }
                    if (snapshot.samplerCount >= 16u) {
                        return fail(ErrorCode::OutOfCapacity, "sampler binding table overflow");
                    }
                    BindingSnapshot::SamplerBinding sampler;
                    sampler.group = static_cast<u32>(g);
                    sampler.binding = remapBinding->binding;
                    sampler.unit = 0;
                    snapshot.samplers[snapshot.samplerCount++] = sampler;
                } else {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "binding type is unavailable in the WebGL2 Tier0 backend");
                }
                snapshot.entries[snapshot.entryCount++] = entry;
                (void)layoutEntry;
            }
            groupTextureBase += bindingLayout->remap.textureUnitsUsed;
        }
        if (snapshot.textureCount > static_cast<u32>(m_contextInfo.maxTextureImageUnits) ||
            snapshot.textureCount > m_caps.limits.maxSampledTexturesPerShaderStage) {
            return fail(ErrorCode::OutOfCapacity,
                        "sampled texture count exceeds probed per-stage WebGL2 texture unit limit");
        }
        if (snapshot.samplerCount > snapshot.textureCount) {
            return fail(ErrorCode::InvalidState, "sampler bindings exceed sampled texture bindings");
        }
        for (u32 i = 0; i < snapshot.samplerCount; ++i) {
            snapshot.samplers[i].unit = snapshot.textures[i].unit;
        }
        if (snapshot.uboCount > static_cast<u32>(m_contextInfo.maxUniformBufferBindings)) {
            return fail(ErrorCode::OutOfCapacity,
                        "uniform buffer bindings exceed probed MAX_UNIFORM_BUFFER_BINDINGS");
        }
        return Result<void>::Success();
    };

    DrawState state;
    CommandStreamReader reader(commandBuffer.Bytes());
    CommandRecordView record;
    while (reader.Next(record)) {
        outExecutedCommands = record.commandIndex + 1u;
        switch (record.op) {
            case CommandOp::BeginRenderPass: {
                const CommandBeginRenderPassPayload* payload = record.TryAs<CommandBeginRenderPassPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed BeginRenderPass payload");
                }
                if (state.inPass) {
                    return fail(ErrorCode::InvalidState, "nested render pass in command buffer");
                }
                if (payload->colorCount > kMaxRenderPassColorAttachments) {
                    return fail(ErrorCode::OutOfCapacity, "render pass color attachment count exceeds limit");
                }
                WebGL2FramebufferDesc framebufferDesc;
                framebufferDesc.colorCount = payload->colorCount;
                AttachmentInfo colorInfos[4];
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    if (payload->colorAttachments[i].resolveTarget.IsValid()) {
                        return fail(ErrorCode::UnsupportedPlatform,
                                    "WebGL2 Tier0 backend does not support multisample resolve targets");
                    }
                    framebufferDesc.colorViews[i] = payload->colorAttachments[i].view;
                }
                if (payload->hasDepth != 0) {
                    framebufferDesc.depthView = payload->depthAttachment.view;
                }
                const Result<void> valid = ValidateFramebufferAttachments(framebufferDesc);
                if (valid.IsErr()) {
                    return valid;
                }
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const Result<void> resolved = ResolveAttachmentInfo(*this, impl, framebufferDesc.colorViews[i],
                                                                        false, colorInfos[i]);
                    if (resolved.IsErr()) {
                        return resolved;
                    }
                }
                AttachmentInfo depthInfo;
                const AttachmentInfo* depthPtr = nullptr;
                if (payload->hasDepth != 0) {
                    const Result<void> resolved =
                            ResolveAttachmentInfo(*this, impl, framebufferDesc.depthView, true, depthInfo);
                    if (resolved.IsErr()) {
                        return resolved;
                    }
                    depthPtr = &depthInfo;
                }
                GlFboAttachmentKey key;
                key.colorCount = payload->colorCount;
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    key.colorViews[i] = framebufferDesc.colorViews[i].value;
                }
                key.depthView = payload->hasDepth != 0 ? framebufferDesc.depthView.value : 0u;
                const Result<u32> fboResult = EnsureFramebuffer(impl, key, colorInfos, payload->colorCount, depthPtr);
                if (fboResult.IsErr()) {
                    return Result<void>::Failure(fboResult.GetError());
                }
                const u32 fbo = fboResult.Value();
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo));
                impl.boundFbo = fbo;
                state = DrawState{};
                state.inPass = true;
                state.fbo = fbo;
                state.colorCount = payload->colorCount;
                if (payload->colorCount > 0) {
                    state.targetWidth = colorInfos[0].width;
                    state.targetHeight = colorInfos[0].height;
                    for (u32 i = 0; i < payload->colorCount; ++i) {
                        state.colorFormats[i] = colorInfos[i].format;
                    }
                } else {
                    state.targetWidth = depthInfo.width;
                    state.targetHeight = depthInfo.height;
                }
                state.depthFormat = payload->hasDepth != 0 ? depthInfo.format : Format::Undefined;
                state.viewport.x = 0.0f;
                state.viewport.y = 0.0f;
                state.viewport.width = static_cast<float>(state.targetWidth);
                state.viewport.height = static_cast<float>(state.targetHeight);
                state.viewport.minDepth = 0.0f;
                state.viewport.maxDepth = 1.0f;
                state.scissor.x = 0;
                state.scissor.y = 0;
                state.scissor.width = state.targetWidth;
                state.scissor.height = state.targetHeight;

                // Render pass LoadOp::Clear clears the entire attachment; GL
                // clears respect scissor/masks, so prepare state through cache.
                SetColorMaskDirect(impl, 0x0F);
                ApplyScissorState(impl, true, 0, 0, static_cast<i32>(state.targetWidth),
                                  static_cast<i32>(state.targetHeight));
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const RenderPassColorAttachment& attachment = payload->colorAttachments[i];
                    if (attachment.loadOp == LoadOp::Clear) {
                        outIssuedNativeCommands = true;
                        ++impl.syncStats.nativeClearCalls;
                        const GLfloat clear[4] = {attachment.clearValue.r, attachment.clearValue.g,
                                                  attachment.clearValue.b, attachment.clearValue.a};
                        glClearBufferfv(GL_COLOR, static_cast<GLint>(i), clear);
                    }
                }
                if (payload->hasDepth != 0) {
                    const RenderPassDepthStencilAttachment& depthAttachment = payload->depthAttachment;
                    if (depthAttachment.depthLoadOp == LoadOp::Clear) {
                        outIssuedNativeCommands = true;
                        ++impl.syncStats.nativeClearCalls;
                        SetDepthMaskDirect(impl, true);
                        const GLfloat clearDepth = depthAttachment.depthClearValue;
                        glClearBufferfv(GL_DEPTH, 0, &clearDepth);
                    }
                    if (depthInfo.stencil && depthAttachment.stencilLoadOp == LoadOp::Clear) {
                        outIssuedNativeCommands = true;
                        ++impl.syncStats.nativeClearCalls;
                        glClearStencil(static_cast<GLint>(depthAttachment.stencilClearValue));
                        glStencilMask(0xFFu);
                        glClear(GL_STENCIL_BUFFER_BIT);
                    }
                }
                if (impl.enableValidation) {
                    const u32 clearError = DrainGlError();
                    if (clearError != 0) {
                        if (impl.lastGlError == 0) {
                            impl.lastGlError = clearError;
                        }
                        if (clearError == kGlContextLostWebgl || clearError == kGlContextLostKhr || IsContextLost()) {
                            impl.contextLost = true;
                            m_contextInfo.contextLost = true;
                            MarkDeviceLost(ErrorCode::DeviceLost);
                            SetDiagGlError(impl, "WebGL2 context lost during render pass clear", clearError);
                            return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                               impl.lastDiagnostic.View(), 0});
                        }
                        SetDiagGlError(impl, "WebGL2 render pass clear failed", clearError);
                        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                                           impl.lastDiagnostic.View(), 0});
                    }
                }
                break;
            }
            case CommandOp::EndRenderPass: {
                if (!state.inPass) {
                    return fail(ErrorCode::InvalidState, "EndRenderPass without an active render pass");
                }
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                impl.boundFbo = 0;
                state.inPass = false;
                break;
            }
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = record.TryAs<CommandSetPipelinePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetPipeline payload");
                }
                ErrorCode code = ErrorCode::Ok;
                const RenderPipelineRecord* pipelineRecord = m_pipelines.Find(payload->pipeline, code);
                if (pipelineRecord == nullptr) {
                    return fail(code, "render pipeline handle is stale or invalid");
                }
                if (FindByRaw(impl.pipelines, payload->pipeline.value) == nullptr) {
                    return fail(ErrorCode::InvalidState, "pipeline has no linked WebGL2 program");
                }
                const Result<void> snapshotResult = buildSnapshot(pipelineRecord->info.layout, state.snapshot);
                if (snapshotResult.IsErr()) {
                    return snapshotResult;
                }
                state.pipeline = payload->pipeline;
                for (u32 g = 0; g < state.snapshot.groupCount; ++g) {
                    state.bindGroups[g] = BindGroupHandle{};
                }
                break;
            }
            case CommandOp::SetBindGroup: {
                const CommandSetBindGroupPayload* payload = record.TryAs<CommandSetBindGroupPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetBindGroup payload");
                }
                if (payload->dynamicOffsetCount != 0) {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "WebGL2 Tier0 backend does not support dynamic offsets");
                }
                if (payload->group >= 4u) {
                    return fail(ErrorCode::OutOfCapacity, "bind group index exceeds WebGL2 backend table");
                }
                ErrorCode code = ErrorCode::Ok;
                const BindGroupRecord* bindGroupRecord = m_bindGroups.Find(payload->bindGroup, code);
                if (bindGroupRecord == nullptr) {
                    return fail(code, "bind group handle is stale or invalid");
                }
                if (bindGroupRecord->group != payload->group) {
                    return fail(ErrorCode::InvalidArgument, "bind group index does not match pipeline layout group");
                }
                state.bindGroups[payload->group] = payload->bindGroup;
                break;
            }
            case CommandOp::SetVertexBuffer: {
                const CommandSetVertexBufferPayload* payload = record.TryAs<CommandSetVertexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetVertexBuffer payload");
                }
                if (payload->slot >= 8u) {
                    return fail(ErrorCode::OutOfCapacity, "vertex buffer slot exceeds WebGL2 backend table");
                }
                const Result<NormalizedBufferDesc> desc = GetBufferDesc(payload->buffer);
                if (desc.IsErr()) {
                    return Result<void>::Failure(desc.GetError());
                }
                if (payload->offset > desc.Value().size) {
                    return fail(ErrorCode::InvalidArgument, "vertex buffer binding offset exceeds buffer size");
                }
                state.vertexBuffers[payload->slot].handle = payload->buffer;
                state.vertexBuffers[payload->slot].offset = payload->offset;
                state.vertexBuffers[payload->slot].bound = true;
                break;
            }
            case CommandOp::SetIndexBuffer: {
                const CommandSetIndexBufferPayload* payload = record.TryAs<CommandSetIndexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetIndexBuffer payload");
                }
                const Result<NormalizedBufferDesc> desc = GetBufferDesc(payload->buffer);
                if (desc.IsErr()) {
                    return Result<void>::Failure(desc.GetError());
                }
                if (payload->offset > desc.Value().size) {
                    return fail(ErrorCode::InvalidArgument, "index buffer binding offset exceeds buffer size");
                }
                state.index.handle = payload->buffer;
                state.index.offset = payload->offset;
                state.index.format = payload->format;
                state.index.bound = true;
                break;
            }
            case CommandOp::SetViewport: {
                const CommandSetViewportPayload* payload = record.TryAs<CommandSetViewportPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetViewport payload");
                }
                state.viewport = payload->viewport;
                break;
            }
            case CommandOp::SetScissor: {
                const CommandSetScissorPayload* payload = record.TryAs<CommandSetScissorPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetScissor payload");
                }
                state.scissor = payload->scissor;
                break;
            }
            case CommandOp::Draw: {
                const CommandDrawPayload* payload = record.TryAs<CommandDrawPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed Draw payload");
                }
                const u64 drawsBefore = impl.syncStats.nativeDrawCalls;
                const Result<void> drawn = ExecuteWebGL2Draw(*this, impl, m_contextInfo, state, false,
                                                             payload->vertexCount,
                                                              payload->instanceCount, payload->firstVertex, 0, 0, 0,
                                                              0);
                if (impl.syncStats.nativeDrawCalls > drawsBefore) {
                    outIssuedNativeCommands = true;
                }
                if (drawn.IsErr()) {
                    if (impl.enableValidation && IsContextLost()) {
                        impl.contextLost = true;
                        m_contextInfo.contextLost = true;
                        MarkDeviceLost(ErrorCode::DeviceLost);
                        return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                           impl.lastDiagnostic.View(), 0});
                    }
                    return drawn;
                }
                break;
            }
            case CommandOp::DrawIndexed: {
                const CommandDrawIndexedPayload* payload = record.TryAs<CommandDrawIndexedPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed DrawIndexed payload");
                }
                const u64 drawsBefore = impl.syncStats.nativeDrawCalls;
                const Result<void> drawn =
                        ExecuteWebGL2Draw(*this, impl, m_contextInfo, state, true,
                                          0, payload->instanceCount, 0, payload->indexCount,
                                          payload->firstIndex, payload->baseVertex, payload->firstInstance);
                if (impl.syncStats.nativeDrawCalls > drawsBefore) {
                    outIssuedNativeCommands = true;
                }
                if (drawn.IsErr()) {
                    if (impl.enableValidation && IsContextLost()) {
                        impl.contextLost = true;
                        m_contextInfo.contextLost = true;
                        MarkDeviceLost(ErrorCode::DeviceLost);
                        return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                           impl.lastDiagnostic.View(), 0});
                    }
                    return drawn;
                }
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = record.TryAs<CommandCopyBufferToBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToBuffer payload");
                }
                const GlBufferEntry* source = FindByRaw(impl.buffers, payload->source.value);
                const GlBufferEntry* destination = FindByRaw(impl.buffers, payload->destination.value);
                if (source == nullptr || destination == nullptr) {
                    return fail(ErrorCode::InvalidHandle, "copy buffer handle has no WebGL2 buffer object");
                }
                outIssuedNativeCommands = true;
                ++impl.syncStats.nativeCopyCalls;
                glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(source->glBuffer));
                glBindBuffer(GL_COPY_WRITE_BUFFER, static_cast<GLuint>(destination->glBuffer));
                glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER,
                                    static_cast<GLintptr>(payload->sourceOffset),
                                    static_cast<GLintptr>(payload->destinationOffset),
                                    static_cast<GLsizeiptr>(payload->size));
                if (impl.enableValidation) {
                    const u32 error = DrainGlError();
                    if (error != 0) {
                        if (impl.lastGlError == 0) {
                            impl.lastGlError = error;
                        }
                        if (error == kGlContextLostWebgl || error == kGlContextLostKhr || IsContextLost()) {
                            impl.contextLost = true;
                            m_contextInfo.contextLost = true;
                            MarkDeviceLost(ErrorCode::DeviceLost);
                            SetDiagGlError(impl, "WebGL2 context lost during buffer copy", error);
                            return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                               impl.lastDiagnostic.View(), 0});
                        }
                        SetDiagGlError(impl, "WebGL2 buffer copy failed", error);
                        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                                           impl.lastDiagnostic.View(), 0});
                    }
                }
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = record.TryAs<CommandCopyBufferToTexturePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToTexture payload");
                }
                GlFormatMapping mapping;
                if (!MapGlFormat(Format::RGBA8Unorm, mapping)) {
                    return fail(ErrorCode::InternalError, "WebGL2 RGBA8 format mapping missing");
                }
                const Result<NormalizedTextureDesc> textureDescResult = GetTextureDesc(payload->texture);
                if (textureDescResult.IsErr()) {
                    return Result<void>::Failure(textureDescResult.GetError());
                }
                GlFormatMapping textureMapping;
                if (!MapGlFormat(textureDescResult.Value().format, textureMapping) ||
                    textureMapping.bytesPerPixel == 0) {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "buffer-to-texture copy requires an uncompressed mapped RGBA/R8 format");
                }
                const u32 tightRow = payload->extent.width * textureMapping.bytesPerPixel;
                const u32 bytesPerRow = payload->bytesPerRow == 0 ? tightRow : payload->bytesPerRow;
                const u32 rowsPerImage = payload->rowsPerImage == 0 ? payload->extent.height : payload->rowsPerImage;
                if (bytesPerRow < tightRow || rowsPerImage < payload->extent.height ||
                    payload->extent.depth != 1u) {
                    return fail(ErrorCode::InvalidArgument, "buffer-to-texture copy layout is invalid");
                }
                const u64 requiredBytes = (static_cast<u64>(payload->extent.height) - 1u) * bytesPerRow + tightRow;
                const Result<NormalizedBufferDesc> bufferDescResult = GetBufferDesc(payload->buffer);
                if (bufferDescResult.IsErr()) {
                    return Result<void>::Failure(bufferDescResult.GetError());
                }
                if (payload->bufferOffset + requiredBytes > bufferDescResult.Value().size) {
                    return fail(ErrorCode::InvalidArgument, "buffer-to-texture copy exceeds source buffer size");
                }
                void* memory = m_allocator.AllocateRaw(static_cast<size_t>(requiredBytes), 8);
                if (memory == nullptr) {
                    return fail(ErrorCode::OutOfMemory, "buffer-to-texture staging allocation failed");
                }
                const GlBufferEntry* source = FindByRaw(impl.buffers, payload->buffer.value);
                if (source == nullptr) {
                    (void)m_allocator.DeallocateRaw(memory, static_cast<size_t>(requiredBytes), 8);
                    return fail(ErrorCode::InvalidHandle, "copy source buffer has no WebGL2 object");
                }
                const Result<void> read = GlGetBufferRange(impl, source->glBuffer, payload->bufferOffset,
                                                           requiredBytes, static_cast<u8*>(memory));
                if (read.IsErr()) {
                    (void)m_allocator.DeallocateRaw(memory, static_cast<size_t>(requiredBytes), 8);
                    return read;
                }
                WebGL2TextureUpload upload;
                upload.texture = payload->texture;
                upload.mipLevel = payload->mipLevel;
                upload.arrayLayer = payload->arrayLayer;
                upload.originX = payload->origin.x;
                upload.originY = payload->origin.y;
                upload.originZ = payload->origin.z;
                upload.width = payload->extent.width;
                upload.height = payload->extent.height;
                upload.depth = 1u;
                upload.bytesPerRow = bytesPerRow;
                upload.rowsPerImage = rowsPerImage;
                outIssuedNativeCommands = true;
                ++impl.syncStats.nativeCopyCalls;
                const Result<void> uploaded =
                        WriteTexturePixels(upload, Span<const u8>(static_cast<const u8*>(memory),
                                                                  static_cast<size_t>(requiredBytes)));
                (void)m_allocator.DeallocateRaw(memory, static_cast<size_t>(requiredBytes), 8);
                if (uploaded.IsErr()) {
                    return uploaded;
                }
                break;
            }
            default:
                return fail(ErrorCode::InternalError, "unknown command op in command buffer");
        }
    }
    if (state.inPass) {
        return fail(ErrorCode::InvalidState, "command buffer ended inside an open render pass");
    }
    if (!impl.enableValidation) {
        const u32 error = DrainGlError();
        if (error != 0) {
            if (impl.lastGlError == 0) {
                impl.lastGlError = error;
            }
            if (error == kGlContextLostWebgl || error == kGlContextLostKhr || IsContextLost()) {
                impl.contextLost = true;
                m_contextInfo.contextLost = true;
                MarkDeviceLost(ErrorCode::DeviceLost);
                SetDiagGlError(impl, "WebGL2 context lost during command submission", error);
                return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                   impl.lastDiagnostic.View(), 0});
            }
            SetDiagGlError(impl, "WebGL2 command buffer submission failed", error);
            return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                               impl.lastDiagnostic.View(), 0});
        }
    }
    if (IsContextLost()) {
        impl.contextLost = true;
        m_contextInfo.contextLost = true;
        MarkDeviceLost(ErrorCode::DeviceLost);
        SetDiag(impl, "WebGL2 context lost during command submission");
        return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                           impl.lastDiagnostic.View(), 0});
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// Buffer / texture helpers and readback
// ---------------------------------------------------------------------------

Result<void> WebGL2Device::ReadBufferRange(BufferHandle buffer, u64 offset, u64 size, Span<u8> out) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    if (out.Size() < size) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"), StringView("readback destination is too small"), 0});
    }
    const Result<NormalizedBufferDesc> desc = GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    if (offset > desc.Value().size || size > desc.Value().size - offset) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"), StringView("readback range exceeds buffer size"), 0});
    }
    if (size == 0) {
        return Result<void>::Success();
    }
    const GlBufferEntry* entry = FindByRaw(m_impl->buffers, buffer.value);
    if (entry == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.WebGL2"), StringView("buffer has no WebGL2 object"), 0});
    }
    return GlGetBufferRange(*m_impl, entry->glBuffer, offset, size, out.Data());
}

Result<void> WebGL2Device::WriteTexturePixels(const WebGL2TextureUpload& upload, Span<const u8> data) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Impl& impl = *m_impl;
    const Result<NormalizedTextureDesc> desc = GetTextureDesc(upload.texture);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    GlTextureEntry* entry = FindByRaw(impl.textures, upload.texture.value);
    if (entry == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.WebGL2"), StringView("texture has no WebGL2 object"), 0});
    }
    GlFormatMapping mapping;
    if (!MapGlFormat(desc.Value().format, mapping) || mapping.bytesPerPixel == 0 || mapping.depth) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "WebGL2 pixel upload requires an uncompressed color texture format");
    }
    if (upload.mipLevel >= desc.Value().mipLevels) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload mip level out of range");
    }
    Extent3D mipExtent;
    if (ComputeMipExtent(desc.Value(), upload.mipLevel, mipExtent).IsErr()) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload mip extent is invalid");
    }
    if (upload.width == 0 || upload.height == 0 || upload.depth != 1u ||
        upload.originX > mipExtent.width || upload.width > mipExtent.width - upload.originX ||
        upload.originY > mipExtent.height || upload.height > mipExtent.height - upload.originY) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload region is out of bounds");
    }
    if (upload.arrayLayer != 0u && upload.arrayLayer >= desc.Value().arrayLayers) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload array layer out of range");
    }
    const u32 tightRow = upload.width * mapping.bytesPerPixel;
    const u32 bytesPerRow = upload.bytesPerRow == 0 ? tightRow : upload.bytesPerRow;
    const u32 rowsPerImage = upload.rowsPerImage == 0 ? upload.height : upload.rowsPerImage;
    if (bytesPerRow < tightRow || rowsPerImage < upload.height) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload row strides are too small");
    }
    const u64 requiredBytes = (static_cast<u64>(upload.height) - 1u) * bytesPerRow + tightRow;
    if (data.Size() < requiredBytes) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload data span is truncated");
    }
    // Compute explicit unpack alignment from the tight row width, then upload
    // top-left ordered rows into the GL bottom-left texture coordinate space.
    u32 alignment = 1u;
    if ((tightRow % 4u) == 0u) {
        alignment = 4u;
    } else if ((tightRow % 2u) == 0u) {
        alignment = 2u;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(alignment));
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    impl.lastUnpackAlignment = alignment;
    const size_t tempBytes = static_cast<size_t>(tightRow) * static_cast<size_t>(upload.height);
    void* temp = impl.allocator.AllocateRaw(tempBytes, 8);
    if (temp == nullptr) {
        return FailWith(impl, ErrorCode::OutOfMemory, "texture upload staging allocation failed");
    }
    u8* staged = static_cast<u8*>(temp);
    for (u32 row = 0; row < upload.height; ++row) {
        const u8* sourceRow = data.Data() + static_cast<size_t>(row) * bytesPerRow;
        u8* destinationRow = staged + static_cast<size_t>(upload.height - 1u - row) * tightRow;
        memcpy(destinationRow, sourceRow, tightRow);
    }
    const u32 glY = mipExtent.height - upload.originY - upload.height;
    if (entry->glTarget == static_cast<u32>(GL_TEXTURE_2D)) {
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(entry->glTexture));
        glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(upload.mipLevel), static_cast<GLint>(upload.originX),
                        static_cast<GLint>(glY), static_cast<GLsizei>(upload.width),
                        static_cast<GLsizei>(upload.height), static_cast<GLenum>(mapping.format),
                        static_cast<GLenum>(mapping.type), staged);
    } else if (entry->glTarget == static_cast<u32>(GL_TEXTURE_2D_ARRAY)) {
        const u32 layer = upload.arrayLayer == 0 ? upload.originZ : upload.arrayLayer;
        glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(entry->glTexture));
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, static_cast<GLint>(upload.mipLevel), static_cast<GLint>(upload.originX),
                        static_cast<GLint>(glY), static_cast<GLint>(layer), static_cast<GLsizei>(upload.width),
                        static_cast<GLsizei>(upload.height), 1, static_cast<GLenum>(mapping.format),
                        static_cast<GLenum>(mapping.type), staged);
    } else {
        (void)impl.allocator.DeallocateRaw(temp, tempBytes, 8);
        return FailWith(impl, ErrorCode::UnsupportedPlatform, "WebGL2 pixel upload supports 2D and 2D-array targets");
    }
    const u32 error = DrainGlError();
    (void)impl.allocator.DeallocateRaw(temp, tempBytes, 8);
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 texture upload failed", error);
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                           impl.lastDiagnostic.View(), 0});
    }
    if (desc.Value().mipLevels == 1u && desc.Value().arrayLayers == 1u && upload.originX == 0 && upload.originY == 0 &&
        upload.originZ == 0 && upload.width == mipExtent.width && upload.height == mipExtent.height) {
        ClearResourceContentsInvalidated(ResourceKind::Texture, upload.texture.value);
    }
    return Result<void>::Success();
}

Result<void> WebGL2Device::ReadTextureRGBA8TopLeft(TextureHandle texture, u32 mipLevel, Span<u8> outRGBA8) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Impl& impl = *m_impl;
    const Result<NormalizedTextureDesc> desc = GetTextureDesc(texture);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    if (desc.Value().format != Format::RGBA8Unorm ||
        desc.Value().dimension != TextureDimension::Dim2D || desc.Value().arrayLayers != 1u) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "direct readback requires a single-layer 2D RGBA8Unorm texture");
    }
    const GlTextureEntry* entry = FindByRaw(impl.textures, texture.value);
    if (entry == nullptr) {
        return FailWith(impl, ErrorCode::InvalidHandle, "texture has no WebGL2 object");
    }
    if (mipLevel >= desc.Value().mipLevels) {
        return FailWith(impl, ErrorCode::InvalidArgument, "readback mip level out of range");
    }
    Extent3D extent;
    if (ComputeMipExtent(desc.Value(), mipLevel, extent).IsErr()) {
        return FailWith(impl, ErrorCode::InvalidArgument, "readback mip extent is invalid");
    }
    const size_t required = static_cast<size_t>(extent.width) * extent.height * 4u;
    if (outRGBA8.Size() < required) {
        return FailWith(impl, ErrorCode::InvalidArgument, "readback destination is too small");
    }
    if (impl.tempFbo == 0) {
        return FailWith(impl, ErrorCode::InvalidState, "readback framebuffer is unavailable");
    }
    const GLuint previous = static_cast<GLuint>(impl.boundFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(impl.tempFbo));
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           static_cast<GLuint>(entry->glTexture), static_cast<GLint>(mipLevel));
    {
        GLenum drawBuffer = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &drawBuffer);
    }
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, static_cast<GLsizei>(extent.width), static_cast<GLsizei>(extent.height), GL_RGBA,
                 GL_UNSIGNED_BYTE, outRGBA8.Data());
    FlipRowsTopLeft(outRGBA8.Data(), extent.width, extent.height, 4u);
    glBindFramebuffer(GL_FRAMEBUFFER, previous);
    const u32 error = DrainGlError();
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 texture readback failed", error);
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                           impl.lastDiagnostic.View(), 0});
    }
    return Result<void>::Success();
}

Result<void> WebGL2Device::ClearDefaultFramebuffer(const ColorF& color, float depth) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Impl& impl = *m_impl;
    const WebGL2ContextInfo& info = GetContextInfo();
    const u32 width = info.drawingBufferWidth;
    const u32 height = info.drawingBufferHeight;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    impl.boundFbo = 0;
    SetColorMaskDirect(impl, 0x0F);
    SetDepthMaskDirect(impl, true);
    ApplyScissorState(impl, true, 0, 0, static_cast<i32>(width), static_cast<i32>(height));
    const GLfloat clearColor[4] = {color.r, color.g, color.b, color.a};
    glClearBufferfv(GL_COLOR, 0, clearColor);
    const GLfloat clearDepth = depth;
    glClearBufferfv(GL_DEPTH, 0, &clearDepth);
    if (impl.enableValidation) {
        const u32 error = DrainGlError();
        if (error != 0) {
            if (impl.lastGlError == 0) {
                impl.lastGlError = error;
            }
            if (error == kGlContextLostWebgl || error == kGlContextLostKhr || IsContextLost()) {
                impl.contextLost = true;
                m_contextInfo.contextLost = true;
                MarkDeviceLost(ErrorCode::DeviceLost);
                SetDiagGlError(impl, "WebGL2 context lost during default framebuffer clear", error);
                return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                   impl.lastDiagnostic.View(), 0});
            }
            SetDiagGlError(impl, "WebGL2 default framebuffer clear failed", error);
            return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                               impl.lastDiagnostic.View(), 0});
        }
    }
    return Result<void>::Success();
}

Result<void> WebGL2Device::ReadDefaultFramebufferRGBA8TopLeft(Span<u8> outRGBA8) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Impl& impl = *m_impl;
    const WebGL2ContextInfo& info = GetContextInfo();
    const u32 width = info.drawingBufferWidth;
    const u32 height = info.drawingBufferHeight;
    const size_t required = static_cast<size_t>(width) * height * 4u;
    if (width == 0 || height == 0 || outRGBA8.Size() < required) {
        return FailWith(impl, ErrorCode::InvalidArgument, "default framebuffer readback destination is invalid");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    impl.boundFbo = 0;
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA, GL_UNSIGNED_BYTE,
                 outRGBA8.Data());
    FlipRowsTopLeft(outRGBA8.Data(), width, height, 4u);
    const u32 error = DrainGlError();
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 default framebuffer readback failed", error);
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                           impl.lastDiagnostic.View(), 0});
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// Framebuffer attachment validation
// ---------------------------------------------------------------------------

Result<void> WebGL2Device::ValidateFramebufferAttachments(const WebGL2FramebufferDesc& desc) const noexcept {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return initialized;
    }
    if (m_impl == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Impl& impl = *m_impl;
    if (desc.colorCount == 0 && !desc.depthView.IsValid()) {
        return FailWith(impl, ErrorCode::InvalidArgument, "framebuffer requires at least one color or depth attachment");
    }
    if (desc.colorCount > 4u || desc.colorCount > m_caps.limits.maxColorAttachments ||
        desc.colorCount > static_cast<u32>(m_contextInfo.maxColorAttachments)) {
        return FailWith(impl, ErrorCode::OutOfCapacity, "framebuffer color attachment count exceeds probed limit");
    }
    struct AttachmentSummary {
        TextureHandle texture{};
        bool valid = false;
        bool depth = false;
        u32 width = 0;
        u32 height = 0;
        u32 mip = 0;
        u32 layer = 0;
        u32 aspect = 0;
        Format format = Format::Undefined;
    };
    AttachmentSummary summaries[5];
    u32 total = 0;
    for (u32 i = 0; i < desc.colorCount; ++i) {
        const TextureViewHandle view = desc.colorViews[i];
        if (!view.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidArgument, "framebuffer color attachment view is invalid");
        }
        const Result<TextureHandle> textureResult = GetTextureViewTexture(view);
        if (textureResult.IsErr()) {
            return Result<void>::Failure(textureResult.GetError());
        }
        const Result<NormalizedTextureViewDesc> viewResult = GetTextureViewDesc(view);
        if (viewResult.IsErr()) {
            return Result<void>::Failure(viewResult.GetError());
        }
        const Result<NormalizedTextureDesc> textureResultDesc = GetTextureDesc(textureResult.Value());
        if (textureResultDesc.IsErr()) {
            return Result<void>::Failure(textureResultDesc.GetError());
        }
        const NormalizedTextureDesc& textureDesc = textureResultDesc.Value();
        if (textureDesc.dimension != TextureDimension::Dim2D || textureDesc.arrayLayers != 1u ||
            textureDesc.sampleCount != 1u) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "framebuffer attachments require single-layer single-sample 2D textures");
        }
        if (!IsColorFormat(textureDesc.format)) {
            return FailWith(impl, ErrorCode::InvalidArgument, "color attachment uses a non-color format");
        }
        if (!GetFormatCapabilities(textureDesc.format).renderAttachment) {
            return FailWith(impl, ErrorCode::UnsupportedPlatform,
                            "color attachment format is not renderable in WebGL2");
        }
        const NormalizedTextureViewDesc& viewDesc = viewResult.Value();
        if (viewDesc.range.aspect != TextureAspect::Color && viewDesc.range.aspect != TextureAspect::All) {
            return FailWith(impl, ErrorCode::InvalidArgument, "color attachment view aspect must be color");
        }
        if (viewDesc.range.baseMipLevel >= textureDesc.mipLevels) {
            return FailWith(impl, ErrorCode::InvalidArgument, "color attachment mip level out of range");
        }
        Extent3D extent;
        if (ComputeMipExtent(textureDesc, viewDesc.range.baseMipLevel, extent).IsErr() || extent.width == 0 ||
            extent.height == 0) {
            return FailWith(impl, ErrorCode::InvalidArgument, "color attachment mip extent invalid");
        }
        summaries[total].texture = textureResult.Value();
        summaries[total].valid = true;
        summaries[total].depth = false;
        summaries[total].width = extent.width;
        summaries[total].height = extent.height;
        summaries[total].mip = viewDesc.range.baseMipLevel;
        summaries[total].layer = viewDesc.range.baseArrayLayer;
        summaries[total].aspect = static_cast<u32>(viewDesc.range.aspect);
        summaries[total].format = textureDesc.format;
        ++total;
    }
    if (desc.depthView.IsValid()) {
        const Result<TextureHandle> textureResult = GetTextureViewTexture(desc.depthView);
        if (textureResult.IsErr()) {
            return Result<void>::Failure(textureResult.GetError());
        }
        const Result<NormalizedTextureViewDesc> viewResult = GetTextureViewDesc(desc.depthView);
        if (viewResult.IsErr()) {
            return Result<void>::Failure(viewResult.GetError());
        }
        const Result<NormalizedTextureDesc> textureResultDesc = GetTextureDesc(textureResult.Value());
        if (textureResultDesc.IsErr()) {
            return Result<void>::Failure(textureResultDesc.GetError());
        }
        const NormalizedTextureDesc& textureDesc = textureResultDesc.Value();
        if (textureDesc.dimension != TextureDimension::Dim2D || textureDesc.arrayLayers != 1u ||
            textureDesc.sampleCount != 1u) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "framebuffer attachments require single-layer single-sample 2D textures");
        }
        if (!IsDepthFormat(textureDesc.format)) {
            return FailWith(impl, ErrorCode::InvalidArgument, "depth attachment uses a non-depth format");
        }
        if (!GetFormatCapabilities(textureDesc.format).renderAttachment) {
            return FailWith(impl, ErrorCode::UnsupportedPlatform,
                            "depth attachment format is not renderable in WebGL2");
        }
        const NormalizedTextureViewDesc& viewDesc = viewResult.Value();
        if (viewDesc.range.aspect != TextureAspect::Depth && viewDesc.range.aspect != TextureAspect::Stencil &&
            viewDesc.range.aspect != TextureAspect::All) {
            return FailWith(impl, ErrorCode::InvalidArgument, "depth attachment view aspect must be depth");
        }
        if (viewDesc.range.baseMipLevel >= textureDesc.mipLevels) {
            return FailWith(impl, ErrorCode::InvalidArgument, "depth attachment mip level out of range");
        }
        Extent3D extent;
        if (ComputeMipExtent(textureDesc, viewDesc.range.baseMipLevel, extent).IsErr() || extent.width == 0 ||
            extent.height == 0) {
            return FailWith(impl, ErrorCode::InvalidArgument, "depth attachment mip extent invalid");
        }
        summaries[total].texture = textureResult.Value();
        summaries[total].valid = true;
        summaries[total].depth = true;
        summaries[total].width = extent.width;
        summaries[total].height = extent.height;
        summaries[total].mip = viewDesc.range.baseMipLevel;
        summaries[total].layer = viewDesc.range.baseArrayLayer;
        summaries[total].aspect = static_cast<u32>(viewDesc.range.aspect);
        summaries[total].format = textureDesc.format;
        ++total;
    }
    if (total == 0) {
        return FailWith(impl, ErrorCode::InvalidArgument, "framebuffer has no attachments");
    }
    const u32 expectedWidth = summaries[0].width;
    const u32 expectedHeight = summaries[0].height;
    for (u32 i = 1; i < total; ++i) {
        if (summaries[i].width != expectedWidth || summaries[i].height != expectedHeight) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "framebuffer attachment extents do not match");
        }
    }
    for (u32 i = 0; i < total; ++i) {
        for (u32 j = i + 1u; j < total; ++j) {
            if (summaries[i].texture.value == summaries[j].texture.value &&
                summaries[i].mip == summaries[j].mip && summaries[i].layer == summaries[j].layer) {
                return FailWith(impl, ErrorCode::AlreadyExists,
                                "duplicate framebuffer attachment subresource");
            }
        }
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// Uniform block reflection and std140 validation
// ---------------------------------------------------------------------------

Result<WebGL2UniformBlockReport> WebGL2Device::ReflectUniformBlock(RenderPipelineHandle pipeline,
                                                                   StringView blockName) const noexcept {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<WebGL2UniformBlockReport>::Failure(initialized.GetError());
    }
    if (m_impl == nullptr || m_impl->contextLost) {
        return Result<WebGL2UniformBlockReport>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), StringView("WebGL2 context is unavailable"), 0});
    }
    Impl& impl = *m_impl;
    const Result<const RenderPipelineInfo*> infoResult = GetRenderPipelineInfo(pipeline);
    if (infoResult.IsErr()) {
        return Result<WebGL2UniformBlockReport>::Failure(infoResult.GetError());
    }
    const GlPipelineEntry* pipelineEntry = FindByRaw(impl.pipelines, pipeline.value);
    if (pipelineEntry == nullptr) {
        return Result<WebGL2UniformBlockReport>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("pipeline has no linked WebGL2 program"), 0});
    }
    if (blockName.IsEmpty() || blockName.Size() >= 128u || blockName.ContainsEmbeddedNul()) {
        return Result<WebGL2UniformBlockReport>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"), StringView("invalid uniform block name"), 0});
    }
    char nameCString[128];
    memcpy(nameCString, blockName.Data(), blockName.Size());
    nameCString[blockName.Size()] = '\0';
    const GLuint program = static_cast<GLuint>(pipelineEntry->glProgram);
    const GLuint blockIndex = glGetUniformBlockIndex(program, nameCString);
    if (blockIndex == GL_INVALID_INDEX) {
        (void)DrainGlError();
        SetDiag(impl, "uniform block not found in linked WebGL2 program");
        return Result<WebGL2UniformBlockReport>::Failure(
                Error{ErrorCode::NotFound, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
    }
    WebGL2UniformBlockReport report;
    report.blockIndex = static_cast<u32>(blockIndex);
    GLint dataSize = 0;
    GLint blockBinding = 0;
    glGetActiveUniformBlockiv(program, blockIndex, GL_UNIFORM_BLOCK_DATA_SIZE, &dataSize);
    glGetActiveUniformBlockiv(program, blockIndex, GL_UNIFORM_BLOCK_BINDING, &blockBinding);
    report.dataSize = static_cast<u32>(dataSize > 0 ? dataSize : 0);
    report.blockBinding = static_cast<u32>(blockBinding);
    GLint activeCount = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &activeCount);
    if (activeCount < 0 || activeCount > 64) {
        (void)DrainGlError();
        return Result<WebGL2UniformBlockReport>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.WebGL2"), StringView("too many active uniforms for reflection"), 0});
    }
    GLuint indices[64];
    GLint blockIndices[64];
    for (GLint i = 0; i < activeCount; ++i) {
        indices[i] = static_cast<GLuint>(i);
    }
    if (activeCount > 0) {
        glGetActiveUniformsiv(program, static_cast<GLsizei>(activeCount), indices, GL_UNIFORM_BLOCK_INDEX,
                              blockIndices);
    }
    for (GLint i = 0; i < activeCount; ++i) {
        if (blockIndices[i] != static_cast<GLint>(blockIndex)) {
            continue;
        }
        char uniformName[128];
        GLsizei nameLength = 0;
        GLint arraySize = 0;
        GLenum type = 0;
        glGetActiveUniform(program, indices[i], static_cast<GLsizei>(sizeof(uniformName)), &nameLength, &arraySize,
                           &type, uniformName);
        uniformName[sizeof(uniformName) - 1u] = '\0';
        char* bracket = strchr(uniformName, '[');
        if (bracket != nullptr) {
            *bracket = '\0';
        }
        GLint offset = 0;
        GLint arrayStride = 0;
        GLint matrixStride = 0;
        GLint rowMajor = 0;
        glGetActiveUniformsiv(program, 1, &indices[i], GL_UNIFORM_OFFSET, &offset);
        glGetActiveUniformsiv(program, 1, &indices[i], GL_UNIFORM_ARRAY_STRIDE, &arrayStride);
        glGetActiveUniformsiv(program, 1, &indices[i], GL_UNIFORM_MATRIX_STRIDE, &matrixStride);
        glGetActiveUniformsiv(program, 1, &indices[i], GL_UNIFORM_IS_ROW_MAJOR, &rowMajor);
        if (report.fieldCount >= 16u) {
            (void)DrainGlError();
            return Result<WebGL2UniformBlockReport>::Failure(
                    Error{ErrorCode::OutOfCapacity, StringView("RHI.WebGL2"), StringView("uniform block has more than 16 active fields"), 0});
        }
        WebGL2UniformBlockField& field = report.fields[report.fieldCount++];
        const size_t copy = strlen(uniformName) >= sizeof(field.name) ? sizeof(field.name) - 1u : strlen(uniformName);
        memcpy(field.name, uniformName, copy);
        field.name[copy] = '\0';
        field.offset = static_cast<u32>(offset > 0 ? offset : 0);
        field.arrayStride = static_cast<u32>(arrayStride > 0 ? arrayStride : 0);
        field.matrixStride = static_cast<u32>(matrixStride > 0 ? matrixStride : 0);
        field.type = static_cast<u32>(type);
        field.size = GlTypeSizeBytesImpl(type) * static_cast<u32>(arraySize > 0 ? arraySize : 1);
        field.rowMajor = rowMajor != 0;
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 uniform block reflection failed", error);
        return Result<WebGL2UniformBlockReport>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), 0});
    }
    (void)infoResult.Value();
    return Result<WebGL2UniformBlockReport>::Success(report);
}

Result<void> WebGL2Device::ValidateUniformBlockLayout(RenderPipelineHandle pipeline, StringView blockName,
                                                      Span<const WebGL2UniformFieldDesc> fields,
                                                      u32 hostStructSize, u32 bufferBindingOffset) const noexcept {
    const Result<WebGL2UniformBlockReport> reportResult = ReflectUniformBlock(pipeline, blockName);
    if (reportResult.IsErr()) {
        return Result<void>::Failure(reportResult.GetError());
    }
    const WebGL2UniformBlockReport report = reportResult.Value();
    Impl& impl = *m_impl;
    if (hostStructSize != report.dataSize) {
        char message[192];
        snprintf(message, sizeof(message),
                 "uniform block '%s' size mismatch: host struct=%u, reflected std140 size=%u",
                 blockName.Data(), hostStructSize, report.dataSize);
        return FailWith(impl, ErrorCode::InvalidArgument, message);
    }
    if (fields.Size() != report.fieldCount) {
        char message[192];
        snprintf(message, sizeof(message),
                 "uniform block '%s' field list mismatch: host fields=%zu, reflected fields=%u",
                 blockName.Data(), fields.Size(), report.fieldCount);
        return FailWith(impl, ErrorCode::InvalidArgument, message);
    }
    bool matched[16] = {};
    for (size_t i = 0; i < fields.Size(); ++i) {
        const WebGL2UniformFieldDesc& expected = fields[i];
        if (expected.name.IsEmpty() || expected.name.ContainsEmbeddedNul()) {
            return FailWith(impl, ErrorCode::InvalidArgument, "uniform field name is invalid",
                            static_cast<u32>(i + 1));
        }
        bool found = false;
        for (u32 j = 0; j < report.fieldCount; ++j) {
            const WebGL2UniformBlockField& actual = report.fields[j];
            if (!expected.name.Equals(StringView(actual.name))) {
                continue;
            }
            found = true;
            if (matched[j]) {
                return FailWith(impl, ErrorCode::AlreadyExists, "duplicate uniform field expectation",
                                static_cast<u32>(i + 1));
            }
            matched[j] = true;
            if (expected.offset != actual.offset) {
                char message[224];
                snprintf(message, sizeof(message),
                         "uniform field '%s' offset mismatch: host=%u, reflected=%u", actual.name,
                         expected.offset, actual.offset);
                return FailWith(impl, ErrorCode::InvalidAlignment, message, static_cast<u32>(i + 1));
            }
            if (expected.size != 0 && expected.size != actual.size) {
                char message[224];
                snprintf(message, sizeof(message),
                         "uniform field '%s' size mismatch: host=%u, reflected=%u", actual.name,
                         expected.size, actual.size);
                return FailWith(impl, ErrorCode::InvalidArgument, message, static_cast<u32>(i + 1));
            }
            const u32 alignment = static_cast<u32>(m_contextInfo.uniformBufferOffsetAlignment);
            if (alignment > 0 && (actual.offset % alignment) != 0) {
                // std140 fields need not be 256-byte aligned; only the binding
                // offset below must honor UNIFORM_BUFFER_OFFSET_ALIGNMENT.
            }
            break;
        }
        if (!found) {
            char message[192];
            snprintf(message, sizeof(message), "uniform field '%.96s' is not present in reflected block",
                     expected.name.Data());
            return FailWith(impl, ErrorCode::NotFound, message, static_cast<u32>(i + 1));
        }
    }
    for (u32 j = 0; j < report.fieldCount; ++j) {
        if (!matched[j]) {
            char message[192];
            snprintf(message, sizeof(message), "reflected uniform field '%s' is missing from host layout",
                     report.fields[j].name);
            return FailWith(impl, ErrorCode::InvalidArgument, message, j + 1u);
        }
    }
    const u32 bindingAlignment = static_cast<u32>(m_contextInfo.uniformBufferOffsetAlignment);
    if (bindingAlignment > 0 && (bufferBindingOffset % bindingAlignment) != 0) {
        char message[224];
        snprintf(message, sizeof(message),
                 "uniform buffer binding offset %u is not aligned to probed UNIFORM_BUFFER_OFFSET_ALIGNMENT=%u",
                 bufferBindingOffset, bindingAlignment);
        return FailWith(impl, ErrorCode::InvalidAlignment, message);
    }
    return Result<void>::Success();
}

#endif // __EMSCRIPTEN__

} // namespace nova::rhi::webgl2
