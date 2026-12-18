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
    struct Entry {
        GLenum type;
        u8 bytes;
    };
    static constexpr Entry kTable[] = {
            {GL_FLOAT_VEC2, 8},       {GL_FLOAT_VEC3, 12},      {GL_FLOAT_VEC4, 16},
            {GL_INT_VEC2, 8},         {GL_INT_VEC3, 12},        {GL_INT_VEC4, 16},
            {GL_UNSIGNED_INT_VEC2, 8},{GL_UNSIGNED_INT_VEC3, 12},{GL_UNSIGNED_INT_VEC4, 16},
            {GL_BOOL_VEC2, 8},        {GL_BOOL_VEC3, 12},       {GL_BOOL_VEC4, 16},
            {GL_FLOAT_MAT2, 16},      {GL_FLOAT_MAT3, 48},      {GL_FLOAT_MAT4, 64},
            {GL_FLOAT_MAT2x3, 32},    {GL_FLOAT_MAT2x4, 32},    {GL_FLOAT_MAT3x2, 32},
            {GL_FLOAT_MAT3x4, 48},    {GL_FLOAT_MAT4x2, 32},    {GL_FLOAT_MAT4x3, 48},
    };
    for (size_t i = 0; i < sizeof(kTable) / sizeof(kTable[0]); ++i) {
        if (kTable[i].type == type) {
            return static_cast<u32>(kTable[i].bytes);
        }
    }
    return 4;
}

#define FailWith2(impl, code, msg) NOVA_GL_FAIL((impl), (code), (msg), 0)
#define FailWith3(impl, code, msg, pos) NOVA_GL_FAIL((impl), (code), (msg), (pos))
#define NOVA_GL_PICK_FAIL(_1, _2, _3, _4, NAME, ...) NAME
#define FailWith(...) NOVA_GL_PICK_FAIL(__VA_ARGS__, FailWith3, FailWith2)(__VA_ARGS__)

bool IsIntegerVertexFormat(VertexFormat format) noexcept {
    return IsVertexFormatInteger(format);
}

u32 VertexFormatToGlType(VertexFormat format, bool& outNormalized) noexcept {
    outNormalized = IsVertexFormatNormalized(format);
    switch (format) {
        case VertexFormat::Float32:
        case VertexFormat::Float32x2:
        case VertexFormat::Float32x3:
        case VertexFormat::Float32x4:
            return static_cast<u32>(GL_FLOAT);
        case VertexFormat::Uint8x4:
        case VertexFormat::Unorm8x4:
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
    if (!(value == value)) {
        return 0;
    }
    constexpr float kMaxSafe = 2147483520.0f;
    if (value >= kMaxSafe) {
        return INT32_MAX;
    }
    if (value <= -kMaxSafe) {
        return INT32_MIN;
    }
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

[[nodiscard]] GLuint SavedBoundFbo(const Impl& impl) noexcept {
    return impl.boundFbo == 0xFFFFFFFFu ? 0u : static_cast<GLuint>(impl.boundFbo);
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
    const GlTextureEntry* glTexture = impl.textures.Find(texture);
    if (glTexture == nullptr) {
        return FailWith(impl, ErrorCode::InvalidHandle, "texture has no WebGL2 object");
    }
    if (!glTexture->isDefaultFramebuffer &&
        (glTexture->glTexture == 0u || glTexture->glTarget != static_cast<u32>(GL_TEXTURE_2D))) {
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
    out.isDefaultFramebuffer = glTexture->isDefaultFramebuffer;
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
                NOVA_GL_ERROR(ErrorCode::InternalError, "glGenFramebuffers failed", 0));
    }
    const GLuint previous = SavedBoundFbo(impl);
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
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
        char message[160];
        snprintf(message, sizeof(message), "WebGL2 framebuffer incomplete (status 0x%04X)",
                 static_cast<u32>(status));
        NOVA_GL_SET_DIAG(impl, message);
#endif
        return Result<u32>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InvalidArgument, 0));
    }
    const u32 errorAfter = DrainGlError();
    if (errorAfter != 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, previous);
        glDeleteFramebuffers(1, &fbo);
        (void)DrainGlError();
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 framebuffer setup failed", errorAfter);
        return Result<u32>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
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
        return Result<u32>::Failure(NOVA_GL_ERROR(ErrorCode::OutOfMemory, "framebuffer cache allocation failed", 0));
    }
    glBindFramebuffer(GL_FRAMEBUFFER, previous);
    return Result<u32>::Success(static_cast<u32>(fbo));
}

void ConfigureVaoState(const GlVaoKey& key, u32& inOutEnabledMask) noexcept {
    u32 usedMask = 0u;
    u32 currentArrayBuffer = 0u;
    for (u32 i = 0; i < key.attribCount; ++i) {
        const GlVaoAttribKey& attr = key.attribs[i];
        if (currentArrayBuffer != attr.glBuffer) {
            glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(attr.glBuffer));
            currentArrayBuffer = attr.glBuffer;
        }
        glEnableVertexAttribArray(attr.location);
        bool normalized = false;
        const u32 glType = VertexFormatToGlType(attr.format, normalized);
        const GLint comps = static_cast<GLint>(VertexFormatComponentCount(attr.format));
        const void* ptr = reinterpret_cast<const void*>(static_cast<uintptr_t>(attr.relativeOffset));
        if (attr.isInteger != 0u) {
            glVertexAttribIPointer(attr.location, comps, static_cast<GLenum>(glType),
                                   static_cast<GLsizei>(attr.stride), ptr);
        } else {
            glVertexAttribPointer(attr.location, comps, static_cast<GLenum>(glType),
                                  (attr.normalized != 0u || normalized) ? GL_TRUE : GL_FALSE,
                                  static_cast<GLsizei>(attr.stride), ptr);
        }
        glVertexAttribDivisor(attr.location, static_cast<GLuint>(attr.divisor));
        usedMask |= (1u << attr.location);
    }
    for (u32 location = 0; location < 32u; ++location) {
        const u32 bit = 1u << location;
        if ((inOutEnabledMask & bit) != 0u && (usedMask & bit) == 0u) {
            glDisableVertexAttribArray(location);
            glVertexAttribDivisor(location, 0u);
        }
    }
    inOutEnabledMask = usedMask;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(key.indexGlBuffer));
}

void BindOrBuildVao(Impl& impl, const GlVaoKey& key) noexcept {
    if (impl.forceRebind) {
        glBindVertexArray(static_cast<GLuint>(impl.scratchVao));
        impl.boundVao = impl.scratchVao;
        ConfigureVaoState(key, impl.scratchEnabledAttribMask);
        ++impl.state.stats.vaoApplies;
        return;
    }

    // Cache lookup
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        GlVaoCacheSlot& slot = impl.vaoCache[i];
        if (slot.valid && slot.glVao != 0u && slot.key == key) {
            slot.lastUsedStamp = ++impl.vaoStampCounter;
            if (impl.boundVao != slot.glVao) {
                glBindVertexArray(static_cast<GLuint>(slot.glVao));
                impl.boundVao = slot.glVao;
            }
            ++impl.state.stats.vaoSkips;
            return;
        }
    }

    // Cache miss: select empty or LRU slot
    u32 victim = 0u;
    bool foundEmpty = false;
    u64 oldestStamp = UINT64_MAX;
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        if (!impl.vaoCache[i].valid) {
            victim = i;
            foundEmpty = true;
            break;
        }
        if (impl.vaoCache[i].lastUsedStamp < oldestStamp) {
            oldestStamp = impl.vaoCache[i].lastUsedStamp;
            victim = i;
        }
    }
    (void)foundEmpty;

    GlVaoCacheSlot& slot = impl.vaoCache[victim];
    if (slot.glVao == 0u) {
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        slot.glVao = static_cast<u32>(vao);
        slot.enabledAttribMask = 0u;
    }
    if (slot.glVao == 0u) {
        // Fallback to scratch VAO if driver refused allocating another VAO
        glBindVertexArray(static_cast<GLuint>(impl.scratchVao));
        impl.boundVao = impl.scratchVao;
        ConfigureVaoState(key, impl.scratchEnabledAttribMask);
        ++impl.state.stats.vaoApplies;
        return;
    }
    glBindVertexArray(static_cast<GLuint>(slot.glVao));
    impl.boundVao = slot.glVao;
    ConfigureVaoState(key, slot.enabledAttribMask);
    slot.valid = true;
    slot.key = key;
    slot.lastUsedStamp = ++impl.vaoStampCounter;
    ++impl.state.stats.vaoApplies;
}

struct ResolvedDrawTexture {
    u32 unit = 0;
    u32 glTexture = 0;
    u32 glTarget = 0;
    u32 glSampler = 0;
    u32 baseMip = 0;
    u32 maxMip = 0;
    u64 texHandleRaw = 0;
    u64 samplerHandleRaw = 0;
    GlTextureEntry* texEntry = nullptr;
};

struct ResolvedDrawUbo {
    u32 blockPoint = 0;
    u32 glBuffer = 0;
    u32 offset = 0;
    u32 size = 0;
    u64 handleRaw = 0;
};

struct ResolvedDrawCall {
    const GlPipelineEntry* pipeline = nullptr;
    const GlProgramEntry* prog = nullptr;
    ResolvedDrawTexture textures[kMaxPipelineSamplers]{};
    ResolvedDrawUbo ubos[kMaxPipelineBlocks]{};
    GlVaoKey vaoKey{};
    u32 indexByteOffset = 0;
    u32 indexGlType = 0;
};

[[nodiscard]] NOVA_WEBGL2_NOINLINE Result<void> ResolveAndValidateWebGL2Draw(
        const WebGL2Device& device, Impl& impl, const WebGL2ContextInfo& contextInfo, const DrawState& state,
        bool indexed, u32 indexCount, u32 firstIndex, i32 baseVertex, u32 firstInstance, u32 pos,
        ResolvedDrawCall* outResolved) noexcept {
    if (!state.inPass) {
        return FailWith(impl, ErrorCode::InvalidState, "draw called outside a render pass", pos);
    }
    if (baseVertex != 0 || firstInstance != 0) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "WebGL2 backend requires baseVertex=0 and firstInstance=0", pos);
    }
    const Result<const RenderPipelineInfo*> pipelineInfoResult = device.GetRenderPipelineInfo(state.pipeline);
    if (pipelineInfoResult.IsErr()) {
        return Result<void>::Failure(pipelineInfoResult.GetError());
    }
    const RenderPipelineInfo* pipelineInfo = pipelineInfoResult.Value();
    if (pipelineInfo == nullptr) {
        return FailWith(impl, ErrorCode::InvalidState, "render pipeline info unavailable", pos);
    }
    const GlPipelineEntry* pipeline = impl.pipelines.Find(state.pipeline);
    if (pipeline == nullptr) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline has no linked WebGL2 program", pos);
    }
    const GlProgramEntry* prog = FindProgramById(impl, pipeline->programId);
    if (prog == nullptr || prog->glProgram == 0u) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline shared GL program is unavailable", pos);
    }
    if (pipeline->hasProgramDesc) {
        if (state.isDefaultFramebuffer && pipeline->outputOrientation != PipelineOutputOrientation::Direct) {
            return FailWith(impl, ErrorCode::InvalidState,
                            "default framebuffer 0 pass requires PipelineOutputOrientation::Direct", pos);
        }
        if (!state.isDefaultFramebuffer && pipeline->outputOrientation != PipelineOutputOrientation::OffscreenFbo) {
            return FailWith(impl, ErrorCode::InvalidState,
                            "offscreen framebuffer pass requires PipelineOutputOrientation::OffscreenFbo", pos);
        }
    }
    if (pipelineInfo->colorTargetCount != state.colorCount) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline color target count does not match pass", pos);
    }
    for (u32 i = 0; i < state.colorCount; ++i) {
        const Format pipelineFormat = *pipelineInfo->colorFormats.TryGet(i);
        if (pipelineFormat != state.colorFormats[i]) {
            return FailWith(impl, ErrorCode::InvalidState, "pipeline color format does not match pass attachment", pos);
        }
    }
    if (pipelineInfo->depthFormat != state.depthFormat) {
        return FailWith(impl, ErrorCode::InvalidState, "pipeline depth format does not match pass", pos);
    }

    const GlBindingPlan& plan = prog->bindingPlan;
    for (u32 i = 0; i < plan.samplerCount; ++i) {
        const GlBindingPlan::CombinedSamplerSlot& slot = plan.samplers[i];
        if (slot.imageGroup >= 4u ||
            slot.unit >= static_cast<u32>(contextInfo.maxCombinedTextureImageUnits)) {
            return FailWith(impl, ErrorCode::OutOfCapacity, "texture unit exceeds probed WebGL2 limit", pos);
        }
        const BindGroupHandle group = state.bindGroups[slot.imageGroup];
        if (!group.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidState, "required bind group is not bound", pos);
        }
        const Result<const Array<NormalizedBindGroupEntry>*> entriesResult = device.GetBindGroupEntries(group);
        if (entriesResult.IsErr()) {
            return Result<void>::Failure(entriesResult.GetError());
        }
        const NormalizedBindGroupEntry* entry = FindBindEntry(*entriesResult.Value(), slot.imageBinding);
        if (entry == nullptr || entry->resource.kind != BindGroupResource::Kind::TextureView) {
            return FailWith(impl, ErrorCode::InvalidState, "sampled texture bind group entry is missing or wrong type", pos);
        }
        const TextureViewHandle view{entry->resource.handle};
        const Result<TextureHandle> textureHandleResult = device.GetTextureViewTexture(view);
        if (textureHandleResult.IsErr()) {
            return Result<void>::Failure(textureHandleResult.GetError());
        }
        const TextureHandle texHandle = textureHandleResult.Value();
        GlTextureEntry* glTex = impl.textures.Find(texHandle);
        if (glTex == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "bound texture view has no WebGL2 texture", pos);
        }
        if (glTex->isDefaultFramebuffer) {
            return FailWith(impl, ErrorCode::InvalidArgument, "default framebuffer 0 cannot be sampled as a texture", pos);
        }
        u32 glSampler = 0;
        u64 samplerHandleRaw = 0;
        if (slot.hasSampler) {
            if (slot.samplerGroup >= 4u) {
                return FailWith(impl, ErrorCode::OutOfCapacity, "sampler bind group index out of range", pos);
            }
            const BindGroupHandle samplerGroup = state.bindGroups[slot.samplerGroup];
            if (!samplerGroup.IsValid()) {
                return FailWith(impl, ErrorCode::InvalidState, "required sampler bind group is not bound", pos);
            }
            const Result<const Array<NormalizedBindGroupEntry>*> samplerEntriesResult =
                    device.GetBindGroupEntries(samplerGroup);
            if (samplerEntriesResult.IsErr()) {
                return Result<void>::Failure(samplerEntriesResult.GetError());
            }
            const NormalizedBindGroupEntry* samplerEntry =
                    FindBindEntry(*samplerEntriesResult.Value(), slot.samplerBinding);
            if (samplerEntry == nullptr || samplerEntry->resource.kind != BindGroupResource::Kind::Sampler) {
                return FailWith(impl, ErrorCode::InvalidState, "sampler bind group entry is missing or wrong type", pos);
            }
            const SamplerHandle sh{samplerEntry->resource.handle};
            const GlSamplerEntry* glSamplerEntry = impl.samplers.Find(sh);
            if (glSamplerEntry == nullptr) {
                return FailWith(impl, ErrorCode::InvalidHandle, "bound sampler has no WebGL2 sampler object", pos);
            }
            glSampler = glSamplerEntry->glSampler;
            samplerHandleRaw = sh.value;
        }
        if (outResolved != nullptr) {
            const Result<NormalizedTextureViewDesc> viewDescResult = device.GetTextureViewDesc(view);
            if (viewDescResult.IsErr()) {
                return Result<void>::Failure(viewDescResult.GetError());
            }
            const NormalizedTextureViewDesc& vdesc = viewDescResult.Value();
            const u32 baseMip = vdesc.range.baseMipLevel;
            const u32 mipCount = vdesc.range.mipLevelCount == 0u ? 1u : vdesc.range.mipLevelCount;
            const u32 maxMip = (baseMip + mipCount - 1u) < glTex->mipLevels
                                       ? (baseMip + mipCount - 1u)
                                       : (glTex->mipLevels > 0u ? glTex->mipLevels - 1u : 0u);
            ResolvedDrawTexture& dst = outResolved->textures[i];
            dst.unit = slot.unit;
            dst.glTexture = glTex->glTexture;
            dst.glTarget = glTex->glTarget;
            dst.texHandleRaw = texHandle.value;
            dst.glSampler = glSampler;
            dst.samplerHandleRaw = samplerHandleRaw;
            dst.texEntry = glTex;
            dst.baseMip = baseMip;
            dst.maxMip = maxMip;
        }
    }

    for (u32 i = 0; i < plan.uboCount; ++i) {
        const GlBindingPlan::UboSlot& uboSlot = plan.ubos[i];
        if (uboSlot.group >= 4u) {
            return FailWith(impl, ErrorCode::OutOfCapacity, "uniform buffer bind group index out of range", pos);
        }
        const BindGroupHandle group = state.bindGroups[uboSlot.group];
        if (!group.IsValid()) {
            return FailWith(impl, ErrorCode::InvalidState, "required uniform buffer bind group is not bound", pos);
        }
        const Result<const Array<NormalizedBindGroupEntry>*> entriesResult = device.GetBindGroupEntries(group);
        if (entriesResult.IsErr()) {
            return Result<void>::Failure(entriesResult.GetError());
        }
        const NormalizedBindGroupEntry* entry = FindBindEntry(*entriesResult.Value(), uboSlot.binding);
        if (entry == nullptr || entry->resource.kind != BindGroupResource::Kind::Buffer) {
            return FailWith(impl, ErrorCode::InvalidState, "uniform buffer bind group entry missing or wrong type", pos);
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
            return FailWith(impl, ErrorCode::InvalidArgument, "uniform buffer binding range exceeds buffer size", pos);
        }
        if (offset > 0x7FFFFFFFull || size > 0x7FFFFFFFull - offset) {
            return FailWith(impl, ErrorCode::OutOfCapacity,
                            "uniform buffer binding range exceeds WebGL2 32-bit GLintptr/GLsizeiptr range", pos);
        }
        const u32 alignment = static_cast<u32>(contextInfo.uniformBufferOffsetAlignment);
        if (alignment != 0 && (offset % alignment) != 0) {
            return FailWith(impl, ErrorCode::InvalidAlignment,
                            "uniform buffer binding offset is not aligned to probed UNIFORM_BUFFER_OFFSET_ALIGNMENT", pos);
        }
        if (size < uboSlot.minByteSize) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "uniform buffer binding size is smaller than reflected block data size", pos);
        }
        if (uboSlot.minByteSize > device.GetLimits().maxUniformBufferBindingSize) {
            return FailWith(impl, ErrorCode::OutOfCapacity,
                            "uniform block data size exceeds probed MAX_UNIFORM_BLOCK_SIZE", pos);
        }
        const GlBufferEntry* glBuf = impl.buffers.Find(buffer);
        if (glBuf == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "uniform buffer has no WebGL2 buffer object", pos);
        }
        if (glBuf->isIndexBuffer) {
            return FailWith(impl, ErrorCode::InvalidArgument, "WebGL2 index buffer cannot be bound as uniform buffer", pos);
        }
        if (outResolved != nullptr) {
            ResolvedDrawUbo& dst = outResolved->ubos[i];
            dst.blockPoint = uboSlot.blockPoint;
            dst.glBuffer = glBuf->glBuffer;
            dst.handleRaw = buffer.value;
            dst.offset = static_cast<u32>(offset);
            dst.size = static_cast<u32>(size);
        }
    }

    bool slotBound[8] = {};
    bool slotPerInstance[8] = {};
    u32 slotGlBuffer[8] = {};
    u64 slotHandleRaw[8] = {};
    u64 slotStride[8] = {};
    u64 slotOffset[8] = {};
    for (size_t b = 0; b < pipelineInfo->vertexBuffers.Size(); ++b) {
        const NormalizedVertexBuffer* layout = pipelineInfo->vertexBuffers.TryGet(b);
        if (layout == nullptr || layout->slot >= 8) {
            return FailWith(impl, ErrorCode::InvalidArgument, "invalid pipeline vertex buffer slot", pos);
        }
        const DrawState::VertexBinding& bound = state.vertexBuffers[layout->slot];
        if (!bound.bound) {
            return FailWith(impl, ErrorCode::InvalidState, "required vertex buffer slot is not bound", pos);
        }
        const Result<NormalizedBufferDesc> descResult = device.GetBufferDesc(bound.handle);
        if (descResult.IsErr()) {
            return Result<void>::Failure(descResult.GetError());
        }
        if (bound.offset > descResult.Value().size) {
            return FailWith(impl, ErrorCode::InvalidArgument, "vertex buffer binding offset exceeds buffer size", pos);
        }
        const GlBufferEntry* glBuf = impl.buffers.Find(bound.handle);
        if (glBuf == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "vertex buffer has no WebGL2 buffer object", pos);
        }
        if (glBuf->isIndexBuffer) {
            return FailWith(impl, ErrorCode::InvalidArgument, "WebGL2 index buffer cannot be bound as vertex buffer", pos);
        }
        slotBound[layout->slot] = true;
        slotPerInstance[layout->slot] = layout->perInstance;
        slotGlBuffer[layout->slot] = glBuf->glBuffer;
        slotHandleRaw[layout->slot] = bound.handle.value;
        slotStride[layout->slot] = layout->stride;
        slotOffset[layout->slot] = bound.offset;
    }
    if (pipelineInfo->vertexAttributes.Size() > kMaxVaoAttribs) {
        return FailWith(impl, ErrorCode::OutOfCapacity, "vertex attribute count exceeds WebGL2 VAO limit", pos);
    }
    for (size_t a = 0; a < pipelineInfo->vertexAttributes.Size(); ++a) {
        const NormalizedVertexAttribute* attribute = pipelineInfo->vertexAttributes.TryGet(a);
        if (attribute == nullptr || attribute->location >= 32u || attribute->bufferSlot >= 8u) {
            return FailWith(impl, ErrorCode::InvalidArgument, "invalid pipeline vertex attribute", pos);
        }
        if (!slotBound[attribute->bufferSlot] || slotStride[attribute->bufferSlot] == 0) {
            return FailWith(impl, ErrorCode::InvalidState, "vertex attribute references an unbound buffer slot", pos);
        }
        if (slotOffset[attribute->bufferSlot] > 0xFFFFFFFFull ||
            attribute->offset > 0xFFFFFFFFull - slotOffset[attribute->bufferSlot]) {
            return FailWith(impl, ErrorCode::InvalidArgument, "vertex attribute relative offset overflows 32-bit range", pos);
        }
        if ((prog->integerAttribMask & (1u << attribute->location)) != 0u &&
            !IsIntegerVertexFormat(attribute->format)) {
            return FailWith(impl, ErrorCode::InvalidArgument,
                            "integer shader vertex attribute requires an integer VertexFormat", pos);
        }
    }

    u32 indexGlBuffer = 0;
    u64 indexHandleRaw = 0;
    u32 indexByteOffset = 0;
    u32 indexGlType = 0;
    if (indexed) {
        if (!state.index.bound) {
            return FailWith(impl, ErrorCode::InvalidState, "indexed draw requires a bound index buffer", pos);
        }
        const Result<NormalizedBufferDesc> descResult = device.GetBufferDesc(state.index.handle);
        if (descResult.IsErr()) {
            return Result<void>::Failure(descResult.GetError());
        }
        const GlBufferEntry* idxBuf = impl.buffers.Find(state.index.handle);
        if (idxBuf == nullptr) {
            return FailWith(impl, ErrorCode::InvalidHandle, "index buffer has no WebGL2 buffer object", pos);
        }
        const u32 indexSize = state.index.format == IndexFormat::Uint16 ? 2u : 4u;
        const u64 indexByteAdvance = static_cast<u64>(firstIndex) * indexSize;
        const u64 indexRangeBytes = static_cast<u64>(indexCount) * indexSize;
        const u64 bufSize = descResult.Value().size;
        if (state.index.offset > bufSize || indexByteAdvance > bufSize - state.index.offset ||
            indexRangeBytes > bufSize - state.index.offset - indexByteAdvance) {
            return FailWith(impl, ErrorCode::InvalidArgument, "index range exceeds index buffer size", pos);
        }
        if (state.index.offset > 0x7FFFFFFFull || indexByteAdvance > 0x7FFFFFFFull - state.index.offset) {
            return FailWith(impl, ErrorCode::OutOfCapacity, "index offset exceeds WebGL2 32-bit pointer range", pos);
        }
        indexGlBuffer = idxBuf->glBuffer;
        indexHandleRaw = state.index.handle.value;
        indexByteOffset = static_cast<u32>(state.index.offset + indexByteAdvance);
        indexGlType = state.index.format == IndexFormat::Uint16 ? static_cast<u32>(GL_UNSIGNED_SHORT)
                                                                : static_cast<u32>(GL_UNSIGNED_INT);
    }

    if (outResolved != nullptr) {
        outResolved->pipeline = pipeline;
        outResolved->prog = prog;
        outResolved->indexByteOffset = indexByteOffset;
        outResolved->indexGlType = indexGlType;
        GlVaoKey& vaoKey = outResolved->vaoKey;
        vaoKey = GlVaoKey{};
        vaoKey.attribCount = static_cast<u32>(pipelineInfo->vertexAttributes.Size());
        vaoKey.indexGlBuffer = indexed ? indexGlBuffer : 0u;
        vaoKey.indexHandleRaw = indexed ? indexHandleRaw : 0u;
        for (u32 a = 0; a < vaoKey.attribCount; ++a) {
            const NormalizedVertexAttribute* attribute = pipelineInfo->vertexAttributes.TryGet(a);
            const u32 slot = attribute->bufferSlot;
            GlVaoAttribKey& dst = vaoKey.attribs[a];
            dst.location = attribute->location;
            dst.glBuffer = slotGlBuffer[slot];
            dst.bufferHandleRaw = slotHandleRaw[slot];
            dst.stride = static_cast<u32>(slotStride[slot]);
            dst.relativeOffset = static_cast<u32>(slotOffset[slot] + attribute->offset);
            dst.format = attribute->format;
            dst.divisor = slotPerInstance[slot] ? 1u : 0u;
            dst.isInteger = ((prog->integerAttribMask & (1u << attribute->location)) != 0u) ? 1u : 0u;
            dst.normalized = IsVertexFormatNormalized(attribute->format) ? 1u : 0u;
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> ValidateWebGL2Draw(const WebGL2Device& device, Impl& impl,
                                              const WebGL2ContextInfo& contextInfo, const DrawState& state,
                                              bool indexed, u32 vertexCount, u32 instanceCount,
                                              u32 firstVertex, u32 indexCount, u32 firstIndex,
                                              i32 baseVertex, u32 firstInstance, u32 pos) noexcept {
    (void)vertexCount;
    (void)instanceCount;
    (void)firstVertex;
    return ResolveAndValidateWebGL2Draw(device, impl, contextInfo, state, indexed, indexCount, firstIndex,
                                        baseVertex, firstInstance, pos, nullptr);
}

[[nodiscard]] NOVA_WEBGL2_NOINLINE Result<void> ExecuteWebGL2Draw(
        WebGL2Device& device, Impl& impl, const WebGL2ContextInfo& contextInfo, const DrawState& state,
        bool indexed, u32 vertexCount, u32 instanceCount, u32 firstVertex, u32 indexCount, u32 firstIndex,
        i32 baseVertex, u32 firstInstance, u32 pos) noexcept {
    ResolvedDrawCall resolved;
    const Result<void> valid = ResolveAndValidateWebGL2Draw(device, impl, contextInfo, state, indexed, indexCount,
                                                            firstIndex, baseVertex, firstInstance, pos, &resolved);
    if (valid.IsErr()) {
        return valid;
    }
    const GlPipelineEntry* pipeline = resolved.pipeline;
    const GlProgramEntry* prog = resolved.prog;
    const GlBindingPlan& plan = prog->bindingPlan;

    // ---- Phase 2: issue GL calls via state cache (zero draw-time glUniformBlockBinding/glUniform1i) ----
    if (impl.forceRebind || impl.boundFbo != state.fbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(state.fbo));
        impl.boundFbo = state.fbo;
    }
    ApplyProgram(impl, prog->glProgram);
    for (u32 i = 0; i < plan.uboCount; ++i) {
        const ResolvedDrawUbo& ubo = resolved.ubos[i];
        ApplyUboBinding(impl, ubo.blockPoint, ubo.glBuffer, ubo.handleRaw, ubo.offset, ubo.size);
    }
    for (u32 i = 0; i < plan.samplerCount; ++i) {
        const ResolvedDrawTexture& tex = resolved.textures[i];
        ApplyTextureUnitBinding(impl, tex.unit, tex.glTarget, tex.glTexture, tex.texHandleRaw,
                                tex.glSampler, tex.samplerHandleRaw);
        if (tex.texEntry != nullptr &&
            (tex.texEntry->glBaseLevel != tex.baseMip || tex.texEntry->glMaxLevel != tex.maxMip)) {
            if (!impl.state.knownActiveTexture || impl.state.activeTextureUnit != tex.unit) {
                glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + static_cast<GLint>(tex.unit)));
                impl.state.knownActiveTexture = true;
                impl.state.activeTextureUnit = tex.unit;
            }
            glBindTexture(static_cast<GLenum>(tex.glTarget), static_cast<GLuint>(tex.glTexture));
            glTexParameteri(static_cast<GLenum>(tex.glTarget), GL_TEXTURE_BASE_LEVEL,
                            static_cast<GLint>(tex.baseMip));
            glTexParameteri(static_cast<GLenum>(tex.glTarget), GL_TEXTURE_MAX_LEVEL,
                            static_cast<GLint>(tex.maxMip));
            tex.texEntry->glBaseLevel = tex.baseMip;
            tex.texEntry->glMaxLevel = tex.maxMip;
        }
    }

    const bool isOffscreenFlipped =
            pipeline->hasProgramDesc && pipeline->outputOrientation == PipelineOutputOrientation::OffscreenFbo;
    ApplyBlendState(impl, pipeline->blend, pipeline->writeMask);
    ApplyDepthState(impl, pipeline->depthStencil);
    ApplyStencilState(impl, pipeline->depthStencil);
    ApplyCullState(impl, *pipeline, isOffscreenFlipped);

    const i32 vpX = FloatToInt(state.viewport.x);
    const i32 vpY = FloatToInt(state.viewport.y);
    const i32 vpW = FloatToInt(state.viewport.width);
    const i32 vpH = FloatToInt(state.viewport.height);
    const i32 glVpY = isOffscreenFlipped ? vpY : (static_cast<i32>(state.targetHeight) - vpY - vpH);
    ApplyViewportState(impl, vpX, glVpY, vpW, vpH, state.viewport.minDepth, state.viewport.maxDepth);

    const i32 glScY = isOffscreenFlipped
                              ? state.scissor.y
                              : (static_cast<i32>(state.targetHeight) - state.scissor.y -
                                 static_cast<i32>(state.scissor.height));
    ApplyScissorState(impl, true, state.scissor.x, glScY, static_cast<i32>(state.scissor.width),
                      static_cast<i32>(state.scissor.height));

    BindOrBuildVao(impl, resolved.vaoKey);

    if (indexed) {
        glDrawElementsInstanced(static_cast<GLenum>(pipeline->topology), static_cast<GLsizei>(indexCount),
                                static_cast<GLenum>(resolved.indexGlType),
                                reinterpret_cast<const void*>(static_cast<uintptr_t>(resolved.indexByteOffset)),
                                static_cast<GLsizei>(instanceCount));
    } else {
        glDrawArraysInstanced(static_cast<GLenum>(pipeline->topology), static_cast<GLint>(firstVertex),
                              static_cast<GLsizei>(vertexCount), static_cast<GLsizei>(instanceCount));
    }
    ++impl.syncStats.nativeDrawCalls;

    // Record row orientation on rendered offscreen color targets for ReadTextureRGBA8TopLeft.
    if (!state.isDefaultFramebuffer) {
        for (u32 i = 0; i < state.colorCount; ++i) {
            GlTextureEntry* targetTex = impl.textures.Find(state.colorTextures[i]);
            if (targetTex != nullptr) {
                targetTex->storedTopRowFirst = isOffscreenFlipped;
            }
        }
    }

    if (impl.enableValidation) {
        const u32 error = DrainGlError();
        if (error != 0) {
            if (impl.lastGlError == 0) {
                impl.lastGlError = error;
            }
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 draw call failed", error);
            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, pos));
        }
    }
    return Result<void>::Success();
}

struct ResolvedB2TCopy {
    const GlBufferEntry* source = nullptr;
    GlTextureEntry* dest = nullptr;
    NormalizedTextureDesc texDesc{};
    GlFormatMapping mapping{};
    u32 tightRow = 0;
    u32 bytesPerRow = 0;
    u32 layer = 0;
    GLenum target = GL_TEXTURE_2D;
};

[[nodiscard]] NOVA_WEBGL2_NOINLINE Result<void> ResolveCopyBufferToTexture(
        const WebGL2Device& dev, Impl& impl, const CommandCopyBufferToTexturePayload& payload, u32 pos,
        ResolvedB2TCopy* out) noexcept {
    const Result<NormalizedTextureDesc> textureDescResult = dev.GetTextureDesc(payload.texture);
    if (textureDescResult.IsErr()) {
        return Result<void>::Failure(textureDescResult.GetError());
    }
    const NormalizedTextureDesc& texDesc = textureDescResult.Value();
    const GlBufferEntry* srcBuf = impl.buffers.Find(payload.buffer);
    GlTextureEntry* dstTex = impl.textures.Find(payload.texture);
    if (srcBuf == nullptr || dstTex == nullptr) {
        return FailWith(impl, ErrorCode::InvalidHandle, "copy source buffer or texture has no WebGL2 object", pos);
    }
    if (srcBuf->isIndexBuffer) {
        return FailWith(impl, ErrorCode::InvalidArgument,
                        "WebGL2 index buffer cannot be used as PBO copy source", pos);
    }
    if (dstTex->isDefaultFramebuffer) {
        return FailWith(impl, ErrorCode::InvalidArgument, "cannot copy buffer directly into default framebuffer 0", pos);
    }
    GlFormatMapping textureMapping;
    if (!MapGlFormat(texDesc.format, textureMapping) ||
        textureMapping.bytesPerPixel == 0 || textureMapping.depth) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform,
                        "buffer-to-texture copy requires an uncompressed mapped color format", pos);
    }
    if (payload.mipLevel >= texDesc.mipLevels) {
        return FailWith(impl, ErrorCode::InvalidArgument, "buffer-to-texture copy mip level out of range", pos);
    }
    Extent3D mipExtent;
    if (ComputeMipExtent(texDesc, payload.mipLevel, mipExtent).IsErr()) {
        return FailWith(impl, ErrorCode::InvalidArgument, "buffer-to-texture copy mip extent is invalid", pos);
    }
    if (payload.extent.width == 0 || payload.extent.height == 0 || payload.extent.depth != 1u ||
        payload.origin.x > mipExtent.width || payload.extent.width > mipExtent.width - payload.origin.x ||
        payload.origin.y > mipExtent.height || payload.extent.height > mipExtent.height - payload.origin.y) {
        return FailWith(impl, ErrorCode::InvalidArgument, "buffer-to-texture copy region is out of bounds", pos);
    }
    const u32 layer = payload.arrayLayer == 0 ? payload.origin.z : payload.arrayLayer;
    if (layer >= texDesc.arrayLayers) {
        return FailWith(impl, ErrorCode::InvalidArgument, "buffer-to-texture copy array layer out of range", pos);
    }
    const u64 tightRow64 = static_cast<u64>(payload.extent.width) * textureMapping.bytesPerPixel;
    const u64 bytesPerRow64 = payload.bytesPerRow == 0 ? tightRow64 : static_cast<u64>(payload.bytesPerRow);
    const u32 rowsPerImage = payload.rowsPerImage == 0 ? payload.extent.height : payload.rowsPerImage;
    if (tightRow64 > 0xFFFFFFFFull || bytesPerRow64 < tightRow64 ||
        rowsPerImage < payload.extent.height) {
        return FailWith(impl, ErrorCode::InvalidArgument, "buffer-to-texture copy layout is invalid", pos);
    }
    const u64 requiredBytes = static_cast<u64>(payload.extent.height - 1u) * bytesPerRow64 + tightRow64;
    const Result<NormalizedBufferDesc> bufferDescResult = dev.GetBufferDesc(payload.buffer);
    if (bufferDescResult.IsErr()) {
        return Result<void>::Failure(bufferDescResult.GetError());
    }
    if (payload.bufferOffset > bufferDescResult.Value().size ||
        requiredBytes > bufferDescResult.Value().size - payload.bufferOffset) {
        return FailWith(impl, ErrorCode::InvalidArgument, "buffer-to-texture copy exceeds source buffer size", pos);
    }
    if (payload.bufferOffset > 0x7FFFFFFFull || requiredBytes > 0x7FFFFFFFull - payload.bufferOffset) {
        return FailWith(impl, ErrorCode::OutOfCapacity, "buffer-to-texture PBO offset exceeds 32-bit WebGL2 range", pos);
    }
    const GLenum target = static_cast<GLenum>(dstTex->glTarget);
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_2D_ARRAY) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform, "WebGL2 PBO copy supports 2D and 2D-array textures", pos);
    }
    if (out != nullptr) {
        out->source = srcBuf;
        out->dest = dstTex;
        out->texDesc = texDesc;
        out->mapping = textureMapping;
        out->tightRow = static_cast<u32>(tightRow64);
        out->bytesPerRow = static_cast<u32>(bytesPerRow64);
        out->layer = layer;
        out->target = target;
    }
    return Result<void>::Success();
}

[[nodiscard]] NOVA_WEBGL2_NOINLINE Result<void> GlGetBufferRange(Impl& impl, u32 glBuffer, bool isIndexBuffer, u64 offset, u64 size,
                                            u8* destination) noexcept {
    if (offset > 0x7FFFFFFFull || size > 0x7FFFFFFFull) {
        return FailWith(impl, ErrorCode::OutOfCapacity, "buffer readback range exceeds JavaScript integer range");
    }
    const GLenum target = isIndexBuffer ? GL_ELEMENT_ARRAY_BUFFER : GL_COPY_READ_BUFFER;
    const u32 prevVao = impl.boundVao;
    if (isIndexBuffer && prevVao != 0u) {
        glBindVertexArray(0);
    }
    glBindBuffer(target, static_cast<GLuint>(glBuffer));
    EM_ASM({
        GLctx.getBufferSubData($0, $1, HEAPU8, $2, $3);
    }, static_cast<int>(target), static_cast<int>(offset),
       static_cast<int>(reinterpret_cast<uintptr_t>(destination)), static_cast<int>(size));
    glBindBuffer(target, 0);
    if (isIndexBuffer && prevVao != 0u) {
        glBindVertexArray(static_cast<GLuint>(prevVao));
    }
    ++impl.syncStats.bufferReadbacks;
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 buffer readback failed", error);
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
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

u32 UploadSubImage2DOrArray(GLenum target, u32 mipLevel, u32 originX, u32 originY, u32 layer,
                            u32 width, u32 height, u32 bytesPerRow, const GlFormatMapping& mapping,
                            const u8* basePtrOrPboOffset) noexcept {
    const u32 bpp = mapping.bytesPerPixel;
    const u32 tightRow = width * bpp;
    u32 alignment = 1u;
    if (height == 1u || bytesPerRow == tightRow) {
        if ((tightRow % 4u) == 0u) {
            alignment = 4u;
        } else if ((tightRow % 2u) == 0u) {
            alignment = 2u;
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(alignment));
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (target == GL_TEXTURE_2D) {
            glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(mipLevel), static_cast<GLint>(originX),
                            static_cast<GLint>(originY), static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                            static_cast<GLenum>(mapping.format), static_cast<GLenum>(mapping.type),
                            basePtrOrPboOffset);
        } else {
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, static_cast<GLint>(mipLevel), static_cast<GLint>(originX),
                            static_cast<GLint>(originY), static_cast<GLint>(layer), static_cast<GLsizei>(width),
                            static_cast<GLsizei>(height), 1, static_cast<GLenum>(mapping.format),
                            static_cast<GLenum>(mapping.type), basePtrOrPboOffset);
        }
    } else if ((bytesPerRow % bpp) == 0u) {
        if ((bytesPerRow % 4u) == 0u) {
            alignment = 4u;
        } else if ((bytesPerRow % 2u) == 0u) {
            alignment = 2u;
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(alignment));
        glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(bytesPerRow / bpp));
        if (target == GL_TEXTURE_2D) {
            glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(mipLevel), static_cast<GLint>(originX),
                            static_cast<GLint>(originY), static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                            static_cast<GLenum>(mapping.format), static_cast<GLenum>(mapping.type),
                            basePtrOrPboOffset);
        } else {
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, static_cast<GLint>(mipLevel), static_cast<GLint>(originX),
                            static_cast<GLint>(originY), static_cast<GLint>(layer), static_cast<GLsizei>(width),
                            static_cast<GLsizei>(height), 1, static_cast<GLenum>(mapping.format),
                            static_cast<GLenum>(mapping.type), basePtrOrPboOffset);
        }
    } else {
        // Non-pixel-aligned row stride (e.g. bytesPerRow=14 with RGBA8 bpp=4): stream row by row
        // directly from the CPU pointer. The PBO path realigns such rows before calling here.
        alignment = 1u;
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(basePtrOrPboOffset);
        for (u32 row = 0; row < height; ++row) {
            const void* rowPtr = reinterpret_cast<const void*>(baseAddr + static_cast<uintptr_t>(row) * bytesPerRow);
            if (target == GL_TEXTURE_2D) {
                glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(mipLevel), static_cast<GLint>(originX),
                                static_cast<GLint>(originY + row), static_cast<GLsizei>(width), 1,
                                static_cast<GLenum>(mapping.format), static_cast<GLenum>(mapping.type), rowPtr);
            } else {
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, static_cast<GLint>(mipLevel), static_cast<GLint>(originX),
                                static_cast<GLint>(originY + row), static_cast<GLint>(layer),
                                static_cast<GLsizei>(width), 1, 1, static_cast<GLenum>(mapping.format),
                                static_cast<GLenum>(mapping.type), rowPtr);
            }
        }
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    return alignment;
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
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    Impl& impl = *m_impl;
    if (impl.syncFaulted) {
        return Result<SubmissionToken>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 sync queue is isolated after previous sync failure", 0));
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
        NOVA_GL_SET_DIAG(impl, "WebGL2 in-flight fence queue capacity exceeded");
        return Result<SubmissionToken>::Failure(
                NOVA_GL_DIAG_ERROR(impl, ErrorCode::OutOfCapacity, 0));
    }
    if (impl.inFlightSyncs.Size() >= impl.inFlightSyncs.Capacity()) {
        const size_t nextCap = impl.inFlightSyncs.Capacity() == 0 ? 32u : impl.inFlightSyncs.Capacity() * 2u;
        const size_t clamped = nextCap > kMaxWebGL2InFlightSyncs ? kMaxWebGL2InFlightSyncs : nextCap;
        if (!impl.inFlightSyncs.Reserve(clamped)) {
            NOVA_GL_SET_DIAG(impl, "WebGL2 in-flight fence queue allocation failed");
            return Result<SubmissionToken>::Failure(
                    NOVA_GL_DIAG_ERROR(impl, ErrorCode::OutOfMemory, 0));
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
    u32 slot = 0u;
    if (impl.failNextFenceCreate) {
        impl.failNextFenceCreate = false;
    } else {
        slot = AccessSync(impl, SyncOp::Create);
    }
    // A valid fence is asynchronous. Do not force a synchronous GL error query
    // on every successful Shipping submission. Null fences and loss still fail.
    const bool contextLost = IsContextLost();
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    const u32 fenceError = (impl.enableValidation || slot == 0u || contextLost) ? DrainGlError() : 0u;
#else
    const u32 fenceError = DrainGlError();
#endif
    if (slot == 0u || fenceError != 0 || contextLost) {
        if (slot != 0u && !IsContextLost()) {
            (void)AccessSync(impl, SyncOp::Delete, slot);
        }
        impl.syncFaulted = true;
        impl.syncStats.syncFaulted = true;
        ++impl.syncStats.fenceWaitFailures;
        if (issuedNativeCommands) {
            MarkPartialExecutionFailure(commandBuffer, commandBuffer.CommandCount());
        }
        if (contextLost || fenceError == kGlContextLostWebgl || fenceError == kGlContextLostKhr || IsContextLost()) {
            impl.contextLost = true;
            m_contextInfo.contextLost = true;
            ClearGlMapsWithoutDelete(impl);
            MarkDeviceLost(ErrorCode::DeviceLost);
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost creating submission fenceSync", fenceError);
            return Result<SubmissionToken>::Failure(
                    NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, 0));
        }
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 glFenceSync failed; in-flight region isolated", fenceError);
        return Result<SubmissionToken>::Failure(
                NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
    }

    GlInFlightSync record;
    record.submissionValue = candidateToken.value;
    record.epoch = candidateToken.epoch;
    record.slot = slot;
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
        if (head.epoch != m_epoch || head.slot == 0u) {
            impl.syncFaulted = true;
            impl.syncStats.syncFaulted = true;
            ++impl.syncStats.fenceWaitFailures;
            NOVA_GL_SET_DIAG(impl, "WebGL2 in-flight fence entry has mismatched epoch or null sync");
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
            status = AccessSync(impl, SyncOp::Poll, head.slot);
        }
        if ((status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED) &&
            AccessSync(impl, SyncOp::Delete, head.slot) != 0u) {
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
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost while polling fenceSync", glErr);
            // Context loss discarded the entire queue, including the processed prefix.
            return;
        } else {
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 clientWaitSync failed; in-flight region isolated", glErr);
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
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    Impl& impl = *m_impl;
    if (impl.syncFaulted) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 sync queue is isolated after previous sync failure", 0));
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
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost during WaitIdle", error);
            return Result<void>::Failure(
                    NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, 0));
        }
        if (error != 0) {
            impl.syncFaulted = true;
            impl.syncStats.syncFaulted = true;
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 WaitIdle glFinish failed", error);
            return Result<void>::Failure(
                    NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
        }
        for (size_t i = 0; i < impl.inFlightSyncs.Size(); ++i) {
            GlInFlightSync* entry = impl.inFlightSyncs.TryGet(i);
            if (entry != nullptr && entry->slot != 0u) {
                if (AccessSync(impl, SyncOp::Delete, entry->slot) == 0u) {
                    impl.syncFaulted = impl.syncStats.syncFaulted = true;
                    ++impl.syncStats.fenceWaitFailures;
                    return NOVA_GL_FAIL(impl, ErrorCode::InternalError, "WebGL2 sync deletion failed", 0);
                }
                entry->slot = 0u;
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

Result<void> WebGL2Device::OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept {
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost || IsContextLost()) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    const Impl& impl = *m_impl;
    if (impl.syncFaulted) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 sync queue is isolated after previous sync failure", 0));
    }
    if (request.segments.Size() > kMaxWebGL2InFlightSyncs ||
        impl.inFlightSyncs.Size() > kMaxWebGL2InFlightSyncs - request.segments.Size()) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfCapacity, "WebGL2 in-flight fence queue capacity exceeded by multi-segment frame", 0));
    }
    for (size_t i = 0; i < request.segments.Size(); ++i) {
        const PlannedSegmentDesc& seg = request.segments[i];
        if (seg.commandBuffer == nullptr) {
            return Result<void>::Failure(
                    NOVA_GL_ERROR(ErrorCode::InvalidArgument, "preflight segment command buffer is null", static_cast<u32>(i)));
        }
        const Result<void> validated = ValidateCommandBuffer(*seg.commandBuffer);
        if (validated.IsErr()) {
            return validated;
        }
    }
    return Result<void>::Success();
}

Result<void> WebGL2Device::ValidateCommandBuffer(const CommandBuffer& commandBuffer) const noexcept {
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    Impl& impl = *m_impl;

    struct ValidationContext {
        const WebGL2Device* device = nullptr;
        Impl* impl = nullptr;
        const CommandBuffer* cb = nullptr;
        DrawState state{};
    };
    ValidationContext vctx;
    vctx.device = this;
    vctx.impl = &impl;
    vctx.cb = &commandBuffer;

    auto validateRecord = [](void* userData, const CommandRecordView& record,
                             const CommandOpSpec& spec) noexcept -> Result<void> {
        (void)spec;
        ValidationContext& ctx = *static_cast<ValidationContext*>(userData);
        const WebGL2Device& dev = *ctx.device;
        Impl& im = *ctx.impl;
        DrawState& state = ctx.state;
        const u32 pos = record.commandIndex + 1u;

#define NOVA_VALIDATE_FAIL(code, message) FailWith(im, (code), (message), pos)
#define fail(code, message) NOVA_VALIDATE_FAIL((code), (message))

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
                const Result<void> valid = dev.ValidateFramebufferAttachments(framebufferDesc);
                if (valid.IsErr()) {
                    return valid;
                }
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const Result<void> resolved =
                            ResolveAttachmentInfo(dev, im, framebufferDesc.colorViews[i], false, colorInfos[i]);
                    if (resolved.IsErr()) {
                        return resolved;
                    }
                }
                AttachmentInfo depthInfo;
                if (payload->hasDepth != 0) {
                    const Result<void> resolved =
                            ResolveAttachmentInfo(dev, im, framebufferDesc.depthView, true, depthInfo);
                    if (resolved.IsErr()) {
                        return resolved;
                    }
                }
                const bool passIsDefault =
                        (payload->colorCount > 0 && colorInfos[0].isDefaultFramebuffer) ||
                        (payload->hasDepth != 0 && depthInfo.isDefaultFramebuffer);
                state = DrawState{};
                state.inPass = true;
                state.isDefaultFramebuffer = passIsDefault;
                state.colorCount = payload->colorCount;
                if (payload->colorCount > 0) {
                    state.targetWidth = colorInfos[0].width;
                    state.targetHeight = colorInfos[0].height;
                    for (u32 i = 0; i < payload->colorCount; ++i) {
                        state.colorFormats[i] = colorInfos[i].format;
                        state.colorTextures[i] = colorInfos[i].texture;
                    }
                } else {
                    state.targetWidth = depthInfo.width;
                    state.targetHeight = depthInfo.height;
                }
                state.depthFormat = payload->hasDepth != 0 ? depthInfo.format : Format::Undefined;
                return Result<void>::Success();
            }
            case CommandOp::EndRenderPass: {
                if (!state.inPass) {
                    return fail(ErrorCode::InvalidState, "EndRenderPass without an active render pass");
                }
                state.inPass = false;
                return Result<void>::Success();
            }
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = record.TryAs<CommandSetPipelinePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetPipeline payload");
                }
                const Result<const RenderPipelineInfo*> infoRes = dev.GetRenderPipelineInfo(payload->pipeline);
                if (infoRes.IsErr()) {
                    return Result<void>::Failure(infoRes.GetError());
                }
                const GlPipelineEntry* glPipe = im.pipelines.Find(payload->pipeline);
                if (glPipe == nullptr) {
                    return fail(ErrorCode::InvalidState, "pipeline has no linked WebGL2 program");
                }
                const GlProgramEntry* prog = FindProgramById(im, glPipe->programId);
                if (prog == nullptr || prog->glProgram == 0u) {
                    return fail(ErrorCode::InvalidState, "pipeline shared GL program missing");
                }
                state.pipeline = payload->pipeline;
                for (u32 g = 0; g < prog->bindingPlan.groupCount && g < 4u; ++g) {
                    state.bindGroups[g] = BindGroupHandle{};
                }
                return Result<void>::Success();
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
                const Result<u32> grpRes = dev.GetBindGroupGroup(payload->bindGroup);
                if (grpRes.IsErr()) {
                    return Result<void>::Failure(grpRes.GetError());
                }
                if (grpRes.Value() != payload->group) {
                    return fail(ErrorCode::InvalidArgument, "bind group index does not match pipeline layout group");
                }
                state.bindGroups[payload->group] = payload->bindGroup;
                return Result<void>::Success();
            }
            case CommandOp::SetVertexBuffer: {
                const CommandSetVertexBufferPayload* payload = record.TryAs<CommandSetVertexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetVertexBuffer payload");
                }
                if (payload->slot >= 8u) {
                    return fail(ErrorCode::OutOfCapacity, "vertex buffer slot exceeds WebGL2 backend table");
                }
                const Result<NormalizedBufferDesc> desc = dev.GetBufferDesc(payload->buffer);
                if (desc.IsErr()) {
                    return Result<void>::Failure(desc.GetError());
                }
                if (payload->offset > desc.Value().size) {
                    return fail(ErrorCode::InvalidArgument, "vertex buffer binding offset exceeds buffer size");
                }
                state.vertexBuffers[payload->slot].handle = payload->buffer;
                state.vertexBuffers[payload->slot].offset = payload->offset;
                state.vertexBuffers[payload->slot].bound = true;
                return Result<void>::Success();
            }
            case CommandOp::SetIndexBuffer: {
                const CommandSetIndexBufferPayload* payload = record.TryAs<CommandSetIndexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetIndexBuffer payload");
                }
                const Result<NormalizedBufferDesc> desc = dev.GetBufferDesc(payload->buffer);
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
                return Result<void>::Success();
            }
            case CommandOp::SetViewport:
                if (record.TryAs<CommandSetViewportPayload>() == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetViewport payload");
                }
                return Result<void>::Success();
            case CommandOp::SetScissor:
                if (record.TryAs<CommandSetScissorPayload>() == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetScissor payload");
                }
                return Result<void>::Success();
            case CommandOp::Draw: {
                const CommandDrawPayload* payload = record.TryAs<CommandDrawPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed Draw payload");
                }
                return ValidateWebGL2Draw(dev, im, dev.m_contextInfo, state, false, payload->vertexCount,
                                          payload->instanceCount, payload->firstVertex, 0, 0, 0, 0, pos);
            }
            case CommandOp::DrawIndexed: {
                const CommandDrawIndexedPayload* payload = record.TryAs<CommandDrawIndexedPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed DrawIndexed payload");
                }
                return ValidateWebGL2Draw(dev, im, dev.m_contextInfo, state, true, 0, payload->instanceCount, 0,
                                          payload->indexCount, payload->firstIndex, payload->baseVertex,
                                          payload->firstInstance, pos);
            }
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = record.TryAs<CommandCopyBufferToBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToBuffer payload");
                }
                const GlBufferEntry* src = im.buffers.Find(payload->source);
                const GlBufferEntry* dst = im.buffers.Find(payload->destination);
                if (src == nullptr || dst == nullptr) {
                    return fail(ErrorCode::InvalidHandle, "copy buffer handle has no WebGL2 buffer object");
                }
                if (src->isIndexBuffer || dst->isIndexBuffer) {
                    return fail(ErrorCode::UnsupportedPlatform,
                                "WebGL2 forbids copyBufferSubData on ELEMENT_ARRAY_BUFFER targets");
                }
                if (payload->sourceOffset > 0x7FFFFFFFull || payload->destinationOffset > 0x7FFFFFFFull ||
                    payload->size > 0x7FFFFFFFull || payload->size > 0x7FFFFFFFull - payload->sourceOffset ||
                    payload->size > 0x7FFFFFFFull - payload->destinationOffset) {
                    return fail(ErrorCode::OutOfCapacity,
                                "buffer copy range exceeds WebGL2 32-bit GLintptr/GLsizeiptr range");
                }
                return Result<void>::Success();
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = record.TryAs<CommandCopyBufferToTexturePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToTexture payload");
                }
                return ResolveCopyBufferToTexture(dev, im, *payload, pos, nullptr);
            }
            case CommandOp::Barriers: {
                const CommandBarriersPayload* payload = record.TryAs<CommandBarriersPayload>();
                if (payload == nullptr || payload->count == 0u) {
                    return fail(ErrorCode::InvalidArgument, "malformed in-stream Barriers payload");
                }
                if (state.inPass) {
                    return fail(ErrorCode::InvalidState, "in-stream Barriers cannot appear inside a render pass");
                }
                const Span<const Barrier> barriers = ctx.cb->Barriers();
                if (payload->first > barriers.Size() || payload->count > barriers.Size() - payload->first) {
                    return fail(ErrorCode::InvalidArgument, "in-stream Barriers range out of bounds");
                }
                for (u32 i = 0; i < payload->count; ++i) {
                    const Barrier& b = barriers[payload->first + i];
                    if (b.kind == ResourceKind::Buffer) {
                        if (im.buffers.Find(BufferHandle{b.handle}) == nullptr) {
                            return fail(ErrorCode::InvalidHandle, "in-stream barrier buffer has no WebGL2 object");
                        }
                    } else if (b.kind == ResourceKind::Texture) {
                        if (im.textures.Find(TextureHandle{b.handle}) == nullptr) {
                            return fail(ErrorCode::InvalidHandle, "in-stream barrier texture has no WebGL2 object");
                        }
                    }
                }
                return Result<void>::Success();
            }
            default:
                return fail(ErrorCode::InternalError, "unknown command op in command buffer");
        }
#undef fail
#undef NOVA_VALIDATE_FAIL
    };

    const CommandStreamValidationResult streamCheck = ValidateCommandStream(
            commandBuffer.Bytes(), commandBuffer.CommandCount(), commandBuffer.Barriers().Size(), validateRecord,
            &vctx);
    if (!streamCheck.ok) {
        const u32 pos = streamCheck.commandPosition != 0u ? streamCheck.commandPosition
                                                          : static_cast<u32>(streamCheck.byteOffset);
        return FailWith(impl, streamCheck.code,
                        streamCheck.message != nullptr ? streamCheck.message : "invalid command stream", pos);
    }
    if (vctx.state.inPass) {
        return FailWith(impl, ErrorCode::InvalidState, "command buffer ended inside an open render pass");
    }
    return Result<void>::Success();
}

Result<void> WebGL2Device::ExecuteCommandBuffer(const CommandBuffer& commandBuffer, bool& outIssuedNativeCommands,
                                                u32& outExecutedCommands) noexcept {
    outIssuedNativeCommands = false;
    outExecutedCommands = 0u;
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    Impl& impl = *m_impl;

#define NOVA_EXEC_FAIL2(code, message) FailWith(impl, (code), (message), 0u)
#define NOVA_EXEC_FAIL3(code, message, position) FailWith(impl, (code), (message), (position))
#define NOVA_EXEC_PICK(_1, _2, _3, NAME, ...) NAME
#define fail(...) NOVA_EXEC_PICK(__VA_ARGS__, NOVA_EXEC_FAIL3, NOVA_EXEC_FAIL2)(__VA_ARGS__)

    DrawState state;
    CommandStreamReader reader(commandBuffer.Bytes());
    CommandRecordView record;
    while (reader.Next(record)) {
        outExecutedCommands = record.commandIndex + 1u;
        const u32 pos = outExecutedCommands;
        switch (record.op) {
            case CommandOp::BeginRenderPass: {
                const CommandBeginRenderPassPayload* payload = record.TryAs<CommandBeginRenderPassPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed BeginRenderPass payload", pos);
                }
                if (state.inPass) {
                    return fail(ErrorCode::InvalidState, "nested render pass in command buffer", pos);
                }
                WebGL2FramebufferDesc framebufferDesc;
                framebufferDesc.colorCount = payload->colorCount;
                AttachmentInfo colorInfos[4];
                for (u32 i = 0; i < payload->colorCount; ++i) {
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
                const bool passIsDefault =
                        (payload->colorCount > 0 && colorInfos[0].isDefaultFramebuffer) ||
                        (payload->hasDepth != 0 && depthInfo.isDefaultFramebuffer);
                u32 fbo = 0u;
                if (passIsDefault) {
                    fbo = 0u;
                    ++impl.syncStats.defaultFramebufferPasses;
                } else {
                    GlFboAttachmentKey key;
                    key.colorCount = payload->colorCount;
                    for (u32 i = 0; i < payload->colorCount; ++i) {
                        key.colorViews[i] = framebufferDesc.colorViews[i].value;
                        key.colorTextures[i] = colorInfos[i].texture.value;
                    }
                    key.depthView = payload->hasDepth != 0 ? framebufferDesc.depthView.value : 0u;
                    key.depthTexture = payload->hasDepth != 0 ? depthInfo.texture.value : 0u;
                    const Result<u32> fboResult = EnsureFramebuffer(impl, key, colorInfos, payload->colorCount, depthPtr);
                    if (fboResult.IsErr()) {
                        return Result<void>::Failure(fboResult.GetError());
                    }
                    fbo = fboResult.Value();
                }
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo));
                impl.boundFbo = fbo;

                state = DrawState{};
                state.inPass = true;
                state.isDefaultFramebuffer = passIsDefault;
                state.fbo = fbo;
                state.colorCount = payload->colorCount;
                if (payload->colorCount > 0) {
                    state.targetWidth = colorInfos[0].width;
                    state.targetHeight = colorInfos[0].height;
                    for (u32 i = 0; i < payload->colorCount; ++i) {
                        state.colorFormats[i] = colorInfos[i].format;
                        state.colorTextures[i] = colorInfos[i].texture;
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
                        SetStencilMaskDirect(impl, 0xFFu);
                        const GLint clearStencil = static_cast<GLint>(depthAttachment.stencilClearValue);
                        glClearBufferiv(GL_STENCIL, 0, &clearStencil);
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
                            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost during render pass clear", clearError);
                            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, pos));
                        }
                        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 render pass clear failed", clearError);
                        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, pos));
                    }
                }
                break;
            }
            case CommandOp::EndRenderPass: {
                if (!state.inPass) {
                    return fail(ErrorCode::InvalidState, "EndRenderPass without an active render pass", pos);
                }
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                impl.boundFbo = 0;
                state.inPass = false;
                break;
            }
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = record.TryAs<CommandSetPipelinePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetPipeline payload", pos);
                }
                const GlPipelineEntry* glPipe = impl.pipelines.Find(payload->pipeline);
                if (glPipe == nullptr) {
                    return fail(ErrorCode::InvalidState, "pipeline has no linked WebGL2 program", pos);
                }
                const GlProgramEntry* prog = FindProgramById(impl, glPipe->programId);
                if (prog == nullptr || prog->glProgram == 0u) {
                    return fail(ErrorCode::InvalidState, "pipeline shared GL program missing", pos);
                }
                state.pipeline = payload->pipeline;
                for (u32 g = 0; g < prog->bindingPlan.groupCount && g < 4u; ++g) {
                    state.bindGroups[g] = BindGroupHandle{};
                }
                break;
            }
            case CommandOp::SetBindGroup: {
                const CommandSetBindGroupPayload* payload = record.TryAs<CommandSetBindGroupPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetBindGroup payload", pos);
                }
                if (payload->group >= 4u) {
                    return fail(ErrorCode::OutOfCapacity, "bind group index exceeds WebGL2 backend table", pos);
                }
                state.bindGroups[payload->group] = payload->bindGroup;
                break;
            }
            case CommandOp::SetVertexBuffer: {
                const CommandSetVertexBufferPayload* payload = record.TryAs<CommandSetVertexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetVertexBuffer payload", pos);
                }
                if (payload->slot >= 8u) {
                    return fail(ErrorCode::OutOfCapacity, "vertex buffer slot exceeds WebGL2 backend table", pos);
                }
                state.vertexBuffers[payload->slot].handle = payload->buffer;
                state.vertexBuffers[payload->slot].offset = payload->offset;
                state.vertexBuffers[payload->slot].bound = true;
                break;
            }
            case CommandOp::SetIndexBuffer: {
                const CommandSetIndexBufferPayload* payload = record.TryAs<CommandSetIndexBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetIndexBuffer payload", pos);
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
                    return fail(ErrorCode::InternalError, "malformed SetViewport payload", pos);
                }
                state.viewport = payload->viewport;
                break;
            }
            case CommandOp::SetScissor: {
                const CommandSetScissorPayload* payload = record.TryAs<CommandSetScissorPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed SetScissor payload", pos);
                }
                state.scissor = payload->scissor;
                break;
            }
            case CommandOp::Draw: {
                const CommandDrawPayload* payload = record.TryAs<CommandDrawPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed Draw payload", pos);
                }
                const u64 drawsBefore = impl.syncStats.nativeDrawCalls;
                const Result<void> drawn = ExecuteWebGL2Draw(*this, impl, m_contextInfo, state, false,
                                                             payload->vertexCount, payload->instanceCount,
                                                             payload->firstVertex, 0, 0, 0, 0, pos);
                if (impl.syncStats.nativeDrawCalls > drawsBefore) {
                    outIssuedNativeCommands = true;
                }
                if (drawn.IsErr()) {
                    if (impl.enableValidation && IsContextLost()) {
                        impl.contextLost = true;
                        m_contextInfo.contextLost = true;
                        MarkDeviceLost(ErrorCode::DeviceLost);
                        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, pos));
                    }
                    return drawn;
                }
                break;
            }
            case CommandOp::DrawIndexed: {
                const CommandDrawIndexedPayload* payload = record.TryAs<CommandDrawIndexedPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed DrawIndexed payload", pos);
                }
                const u64 drawsBefore = impl.syncStats.nativeDrawCalls;
                const Result<void> drawn = ExecuteWebGL2Draw(*this, impl, m_contextInfo, state, true, 0,
                                                             payload->instanceCount, 0, payload->indexCount,
                                                             payload->firstIndex, payload->baseVertex,
                                                             payload->firstInstance, pos);
                if (impl.syncStats.nativeDrawCalls > drawsBefore) {
                    outIssuedNativeCommands = true;
                }
                if (drawn.IsErr()) {
                    if (impl.enableValidation && IsContextLost()) {
                        impl.contextLost = true;
                        m_contextInfo.contextLost = true;
                        MarkDeviceLost(ErrorCode::DeviceLost);
                        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, pos));
                    }
                    return drawn;
                }
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = record.TryAs<CommandCopyBufferToBufferPayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToBuffer payload", pos);
                }
                const GlBufferEntry* source = impl.buffers.Find(payload->source);
                const GlBufferEntry* destination = impl.buffers.Find(payload->destination);
                if (source == nullptr || destination == nullptr) {
                    return fail(ErrorCode::InvalidHandle, "copy buffer handle has no WebGL2 buffer object", pos);
                }
                outIssuedNativeCommands = true;
                ++impl.syncStats.nativeCopyCalls;
                glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(source->glBuffer));
                glBindBuffer(GL_COPY_WRITE_BUFFER, static_cast<GLuint>(destination->glBuffer));
                glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER,
                                    static_cast<GLintptr>(payload->sourceOffset),
                                    static_cast<GLintptr>(payload->destinationOffset),
                                    static_cast<GLsizeiptr>(payload->size));
                glBindBuffer(GL_COPY_READ_BUFFER, 0);
                glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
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
                            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost during buffer copy", error);
                            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, pos));
                        }
                        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 buffer copy failed", error);
                        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, pos));
                    }
                }
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = record.TryAs<CommandCopyBufferToTexturePayload>();
                if (payload == nullptr) {
                    return fail(ErrorCode::InternalError, "malformed CopyBufferToTexture payload", pos);
                }
                ResolvedB2TCopy copy;
                const Result<void> validCopy = ResolveCopyBufferToTexture(*this, impl, *payload, pos, &copy);
                if (validCopy.IsErr()) {
                    return validCopy;
                }
                const NormalizedTextureDesc& texDesc = copy.texDesc;
                const GlFormatMapping& textureMapping = copy.mapping;
                const GlBufferEntry* source = copy.source;
                GlTextureEntry* dest = copy.dest;
                const u32 tightRow = copy.tightRow;
                const u32 bytesPerRow = copy.bytesPerRow;
                const u32 layer = copy.layer;
                const GLenum target = copy.target;

                // Pure GPU PBO upload: zero glGetBufferSubData readback, zero CPU copy, zero CPU flip!
                outIssuedNativeCommands = true;
                ++impl.syncStats.nativeCopyCalls;
                ++impl.syncStats.pboTextureUploads;
                glActiveTexture(GL_TEXTURE0);
                InvalidateTextureUnitCache(impl, 0u);
                glBindTexture(target, static_cast<GLuint>(dest->glTexture));
                // ANGLE/D3D11 can round a non-texel-aligned PBO offset down, even with
                // UNPACK_ALIGNMENT=1. Realign on the GPU using at most one reusable row.
                const u32 bpp = textureMapping.bytesPerPixel;
                if (payload->bufferOffset % bpp != 0u ||
                    (payload->extent.height > 1u && bytesPerRow % bpp != 0u)) {
                    auto allocationFailure = [&](u32 error) -> Result<void> {
                        if (error == kGlContextLostWebgl || error == kGlContextLostKhr || IsContextLost()) {
                            impl.contextLost = true;
                            m_contextInfo.contextLost = true;
                            ClearGlMapsWithoutDelete(impl);
                            MarkDeviceLost(ErrorCode::DeviceLost);
                            return fail(ErrorCode::DeviceLost, "context lost during PBO row allocation", pos);
                        }
                        if (impl.lastGlError == 0) {
                            impl.lastGlError = error;
                        }
                        return fail(error == GL_OUT_OF_MEMORY ? ErrorCode::OutOfMemory : ErrorCode::InternalError,
                                    "PBO row allocation failed", pos);
                    };
                    if (impl.unpackRowBuffer == 0) {
                        glGenBuffers(1, &impl.unpackRowBuffer);
                        if (impl.unpackRowBuffer == 0) {
                            return allocationFailure(DrainGlError());
                        }
                    }
                    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, impl.unpackRowBuffer);
                    if (impl.unpackRowCapacity < tightRow) {
                        glBufferData(GL_PIXEL_UNPACK_BUFFER, tightRow, nullptr, GL_STREAM_COPY);
                        const u32 error = DrainGlError();
                        if (error != 0) {
                            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                            return allocationFailure(error);
                        }
                        impl.unpackRowCapacity = tightRow;
                    }
                    glBindBuffer(GL_COPY_READ_BUFFER, source->glBuffer);
                    for (u32 row = 0; row < payload->extent.height; ++row) {
                        const u32 offset = static_cast<u32>(payload->bufferOffset) + row * bytesPerRow;
                        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_PIXEL_UNPACK_BUFFER, offset, 0, tightRow);
                        impl.lastUnpackAlignment = UploadSubImage2DOrArray(
                                target, payload->mipLevel, payload->origin.x, payload->origin.y + row, layer,
                                payload->extent.width, 1u, tightRow, textureMapping, nullptr);
                    }
                    glBindBuffer(GL_COPY_READ_BUFFER, 0);
                } else {
                    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, source->glBuffer);
                    const u8* pboOffsetPtr =
                            reinterpret_cast<const u8*>(static_cast<uintptr_t>(payload->bufferOffset));
                    impl.lastUnpackAlignment = UploadSubImage2DOrArray(
                            target, payload->mipLevel, payload->origin.x, payload->origin.y, layer,
                            payload->extent.width, payload->extent.height, bytesPerRow, textureMapping, pboOffsetPtr);
                }
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                dest->storedTopRowFirst = true;

                Extent3D mipExtent;
                if (texDesc.mipLevels == 1u && texDesc.arrayLayers == 1u &&
                    ComputeMipExtent(texDesc, payload->mipLevel, mipExtent).IsOk() &&
                    payload->origin.x == 0 && payload->origin.y == 0 && payload->origin.z == 0 &&
                    payload->extent.width == mipExtent.width && payload->extent.height == mipExtent.height) {
                    ClearResourceContentsInvalidated(ResourceKind::Texture, payload->texture.value);
                }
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
                            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost during PBO buffer-to-texture copy", error);
                            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, pos));
                        }
                        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 PBO buffer-to-texture copy failed", error);
                        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, pos));
                    }
                }
                break;
            }
            case CommandOp::Barriers: {
                const CommandBarriersPayload* payload = record.TryAs<CommandBarriersPayload>();
                if (payload == nullptr || payload->count == 0u) {
                    return fail(ErrorCode::InvalidArgument, "malformed in-stream Barriers payload", pos);
                }
                if (state.inPass) {
                    return fail(ErrorCode::InvalidState, "in-stream Barriers cannot appear inside a render pass", pos);
                }
                impl.syncStats.inStreamBarriersConsumed += payload->count;
                break;
            }
            default:
                return fail(ErrorCode::InternalError, "unknown command op in command buffer", pos);
        }
    }
    if (state.inPass) {
        return fail(ErrorCode::InvalidState, "command buffer ended inside an open render pass");
    }
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
    // Development without per-command validation checks once per stream.
    // Shipping keeps the dry run, explicit validation and device loss checks.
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
                NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost during command submission", error);
                return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, 0));
            }
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 command buffer submission failed", error);
            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
        }
    }
#endif
    if (IsContextLost()) {
        impl.contextLost = true;
        m_contextInfo.contextLost = true;
        MarkDeviceLost(ErrorCode::DeviceLost);
        NOVA_GL_SET_DIAG(impl, "WebGL2 context lost during command submission");
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, 0));
    }
    return Result<void>::Success();
#undef fail
#undef NOVA_EXEC_PICK
#undef NOVA_EXEC_FAIL3
#undef NOVA_EXEC_FAIL2
}

// ---------------------------------------------------------------------------
// Buffer / texture helpers and readback
// ---------------------------------------------------------------------------

void WebGL2Device::RetireDrainedInFlightSyncs() noexcept {
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost || m_impl->syncFaulted || IsLost()) {
        return;
    }
    Impl& impl = *m_impl;
    if (impl.forcedFenceTimeoutPolls != 0u || impl.failNextFenceWait || impl.inFlightSyncs.IsEmpty()) {
        return;
    }
    for (size_t i = 0; i < impl.inFlightSyncs.Size(); ++i) {
        GlInFlightSync* entry = impl.inFlightSyncs.TryGet(i);
        if (entry != nullptr && entry->slot != 0u) {
            if (AccessSync(impl, SyncOp::Delete, entry->slot) == 0u) {
                impl.syncFaulted = impl.syncStats.syncFaulted = true;
                ++impl.syncStats.fenceWaitFailures;
                return;
            }
            entry->slot = 0u;
            ++impl.syncStats.fencesSignaled;
            ++impl.syncStats.fencesDeleted;
        }
    }
    impl.inFlightSyncs.Clear();
    impl.syncStats.inFlightBatches = 0u;
    if (LastSubmittedToken().value > CompletedSubmissionValue()) {
        SetCompletedSubmissionValue(LastSubmittedToken().value);
    }
    CollectGarbage();
}

Result<void> WebGL2Device::ReadBufferRange(BufferHandle buffer, u64 offset, u64 size, Span<u8> out) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    if (out.Size() < size) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "readback destination is too small", 0));
    }
    const Result<NormalizedBufferDesc> desc = GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    if (offset > desc.Value().size || size > desc.Value().size - offset) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "readback range exceeds buffer size", 0));
    }
    if (size == 0) {
        return Result<void>::Success();
    }
    if (out.Data() == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "readback destination pointer is null", 0));
    }
    const GlBufferEntry* entry = m_impl->buffers.Find(buffer);
    if (entry == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidHandle, "buffer has no WebGL2 object", 0));
    }
    const Result<void> read = GlGetBufferRange(*m_impl, entry->glBuffer, entry->isIndexBuffer, offset, size, out.Data());
    if (read.IsOk()) {
        RetireDrainedInFlightSyncs();
    }
    return read;
}

Result<void> WebGL2Device::WriteTexturePixels(const WebGL2TextureUpload& upload, Span<const u8> data) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    Impl& impl = *m_impl;
    const Result<NormalizedTextureDesc> desc = GetTextureDesc(upload.texture);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    GlTextureEntry* entry = impl.textures.Find(upload.texture);
    if (entry == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidHandle, "texture has no WebGL2 object", 0));
    }
    if (entry->isDefaultFramebuffer) {
        return FailWith(impl, ErrorCode::InvalidArgument, "cannot write pixels directly into default framebuffer 0");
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
    const u32 layer = upload.arrayLayer == 0 ? upload.originZ : upload.arrayLayer;
    if (layer >= desc.Value().arrayLayers) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload array layer out of range");
    }
    const u64 tightRow64 = static_cast<u64>(upload.width) * mapping.bytesPerPixel;
    const u64 bytesPerRow64 = upload.bytesPerRow == 0 ? tightRow64 : static_cast<u64>(upload.bytesPerRow);
    const u32 rowsPerImage = upload.rowsPerImage == 0 ? upload.height : upload.rowsPerImage;
    if (tightRow64 > 0xFFFFFFFFull || bytesPerRow64 < tightRow64 || rowsPerImage < upload.height) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload row strides are too small");
    }
    const u64 requiredBytes = static_cast<u64>(upload.height - 1u) * bytesPerRow64 + tightRow64;
    if (data.Data() == nullptr || data.Size() < requiredBytes) {
        return FailWith(impl, ErrorCode::InvalidArgument, "texture upload data span is truncated");
    }

    const GLenum target = static_cast<GLenum>(entry->glTarget);
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_2D_ARRAY) {
        return FailWith(impl, ErrorCode::UnsupportedPlatform, "WebGL2 pixel upload supports 2D and 2D-array targets");
    }

    // Zero-copy, zero-flip direct top-row-first CPU upload!
    // Always unbind PIXEL_UNPACK_BUFFER before passing a client pointer.
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
    InvalidateTextureUnitCache(impl, 0u);
    glBindTexture(target, static_cast<GLuint>(entry->glTexture));
    impl.lastUnpackAlignment = UploadSubImage2DOrArray(
            target, upload.mipLevel, upload.originX, upload.originY, layer,
            upload.width, upload.height, static_cast<u32>(bytesPerRow64), mapping, data.Data());
    entry->storedTopRowFirst = true;
    ++impl.syncStats.cpuTextureUploads;

    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 texture upload failed", error);
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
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
    const GlTextureEntry* entry = impl.textures.Find(texture);
    if (entry == nullptr) {
        return FailWith(impl, ErrorCode::InvalidHandle, "texture has no WebGL2 object");
    }
    if (entry->isDefaultFramebuffer) {
        return FailWith(impl, ErrorCode::InvalidArgument,
                        "use ReadDefaultFramebufferRGBA8TopLeft to read back default framebuffer 0");
    }
    if (mipLevel >= desc.Value().mipLevels) {
        return FailWith(impl, ErrorCode::InvalidArgument, "readback mip level out of range");
    }
    Extent3D extent;
    if (ComputeMipExtent(desc.Value(), mipLevel, extent).IsErr()) {
        return FailWith(impl, ErrorCode::InvalidArgument, "readback mip extent is invalid");
    }
    const u64 pixelCount64 = static_cast<u64>(extent.width) * static_cast<u64>(extent.height);
    if (pixelCount64 > (UINT64_MAX / 4u) || pixelCount64 * 4u > SIZE_MAX) {
        return FailWith(impl, ErrorCode::OutOfCapacity, "readback byte size exceeds addressable range");
    }
    const size_t required = static_cast<size_t>(pixelCount64 * 4u);
    if (outRGBA8.Data() == nullptr || outRGBA8.Size() < required) {
        return FailWith(impl, ErrorCode::InvalidArgument, "readback destination is too small");
    }
    if (impl.tempFbo == 0) {
        return FailWith(impl, ErrorCode::InvalidState, "readback framebuffer is unavailable");
    }
    const GLuint previous = SavedBoundFbo(impl);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(impl.tempFbo));
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           static_cast<GLuint>(entry->glTexture), static_cast<GLint>(mipLevel));
    {
        GLenum drawBuffer = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &drawBuffer);
    }
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, static_cast<GLsizei>(extent.width), static_cast<GLsizei>(extent.height), GL_RGBA,
                 GL_UNSIGNED_BYTE, outRGBA8.Data());
    if (!entry->storedTopRowFirst) {
        FlipRowsTopLeft(outRGBA8.Data(), extent.width, extent.height, 4u);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, previous);
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 texture readback failed", error);
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
    }
    RetireDrainedInFlightSyncs();
    return Result<void>::Success();
}

Result<void> WebGL2Device::ClearDefaultFramebuffer(const ColorF& color, float depth) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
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
                NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 context lost during default framebuffer clear", error);
                return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::DeviceLost, 0));
            }
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 default framebuffer clear failed", error);
            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    Impl& impl = *m_impl;
    const WebGL2ContextInfo& info = GetContextInfo();
    const u32 width = info.drawingBufferWidth;
    const u32 height = info.drawingBufferHeight;
    const u64 pixelCount64 = static_cast<u64>(width) * static_cast<u64>(height);
    if (width == 0 || height == 0 || pixelCount64 > (UINT64_MAX / 4u) || pixelCount64 * 4u > SIZE_MAX) {
        return FailWith(impl, ErrorCode::InvalidArgument, "default framebuffer readback dimensions are invalid");
    }
    const size_t required = static_cast<size_t>(pixelCount64 * 4u);
    if (outRGBA8.Data() == nullptr || outRGBA8.Size() < required) {
        return FailWith(impl, ErrorCode::InvalidArgument, "default framebuffer readback destination is invalid");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    impl.boundFbo = 0;
    glReadBuffer(GL_BACK);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA, GL_UNSIGNED_BYTE,
                 outRGBA8.Data());
    FlipRowsTopLeft(outRGBA8.Data(), width, height, 4u);
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 default framebuffer readback failed", error);
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
    }
    RetireDrainedInFlightSyncs();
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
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
        bool isDefault = false;
        u32 width = 0;
        u32 height = 0;
        u32 mip = 0;
        u32 layer = 0;
        u32 aspect = 0;
        Format format = Format::Undefined;
    };
    AttachmentSummary summaries[5];
    u32 total = 0;
    bool anyDefault = false;
    bool anyOffscreen = false;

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
        const GlTextureEntry* glTex = impl.textures.Find(textureResult.Value());
        const bool isDefault = glTex != nullptr && glTex->isDefaultFramebuffer;
        if (isDefault) {
            anyDefault = true;
        } else {
            anyOffscreen = true;
        }
        summaries[total].texture = textureResult.Value();
        summaries[total].valid = true;
        summaries[total].depth = false;
        summaries[total].isDefault = isDefault;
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
        const GlTextureEntry* glTex = impl.textures.Find(textureResult.Value());
        const bool isDefault = glTex != nullptr && glTex->isDefaultFramebuffer;
        if (isDefault) {
            anyDefault = true;
        } else {
            anyOffscreen = true;
        }
        summaries[total].texture = textureResult.Value();
        summaries[total].valid = true;
        summaries[total].depth = true;
        summaries[total].isDefault = isDefault;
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
    if (anyDefault && anyOffscreen) {
        return FailWith(impl, ErrorCode::InvalidArgument,
                        "cannot mix default framebuffer 0 attachments with offscreen texture attachments");
    }
    if (anyDefault && desc.colorCount > 1u) {
        return FailWith(impl, ErrorCode::InvalidArgument,
                        "default framebuffer 0 supports at most one color attachment");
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
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    Impl& impl = *m_impl;
    const Result<const RenderPipelineInfo*> infoResult = GetRenderPipelineInfo(pipeline);
    if (infoResult.IsErr()) {
        return Result<WebGL2UniformBlockReport>::Failure(infoResult.GetError());
    }
    const GlPipelineEntry* pipelineEntry = impl.pipelines.Find(pipeline);
    if (pipelineEntry == nullptr) {
        return Result<WebGL2UniformBlockReport>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "pipeline has no linked WebGL2 program", 0));
    }
    if (blockName.IsEmpty() || blockName.Size() >= 128u || blockName.ContainsEmbeddedNul()) {
        return Result<WebGL2UniformBlockReport>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "invalid uniform block name", 0));
    }
    char nameCString[128];
    memcpy(nameCString, blockName.Data(), blockName.Size());
    nameCString[blockName.Size()] = '\0';
    const GLuint program = static_cast<GLuint>(pipelineEntry->glProgram);
    const GLuint blockIndex = glGetUniformBlockIndex(program, nameCString);
    if (blockIndex == GL_INVALID_INDEX) {
        (void)DrainGlError();
        NOVA_GL_SET_DIAG(impl, "uniform block not found in linked WebGL2 program");
        return Result<WebGL2UniformBlockReport>::Failure(
                NOVA_GL_DIAG_ERROR(impl, ErrorCode::NotFound, 0));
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
                NOVA_GL_ERROR(ErrorCode::OutOfCapacity, "too many active uniforms for reflection", 0));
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
                    NOVA_GL_ERROR(ErrorCode::OutOfCapacity, "uniform block has more than 16 active fields", 0));
        }
        WebGL2UniformBlockField& field = report.fields[report.fieldCount++];
        const size_t copy = strlen(uniformName) >= sizeof(field.name) ? sizeof(field.name) - 1u : strlen(uniformName);
        memcpy(field.name, uniformName, copy);
        field.name[copy] = '\0';
        field.offset = static_cast<u32>(offset > 0 ? offset : 0);
        field.arrayStride = static_cast<u32>(arrayStride > 0 ? arrayStride : 0);
        field.matrixStride = static_cast<u32>(matrixStride > 0 ? matrixStride : 0);
        field.type = static_cast<u32>(type);
        const u32 elemSize = GlTypeSizeBytesImpl(type);
        const u32 elemCount = arraySize > 0 ? static_cast<u32>(arraySize) : 1u;
        field.size = (elemSize > 0u && elemCount > (UINT32_MAX / elemSize)) ? UINT32_MAX : elemSize * elemCount;
        field.rowMajor = rowMajor != 0;
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 uniform block reflection failed", error);
        return Result<WebGL2UniformBlockReport>::Failure(
                NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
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
    (void)impl;
    if (hostStructSize != report.dataSize) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
        char message[192];
        snprintf(message, sizeof(message),
                 "uniform block '%.*s' size mismatch: host struct=%u, reflected std140 size=%u",
                 static_cast<int>(blockName.Size()), blockName.Data(), hostStructSize, report.dataSize);
        return FailWith(impl, ErrorCode::InvalidArgument, message);
#else
        return FailWith(impl, ErrorCode::InvalidArgument, "");
#endif
    }
    if (fields.Size() != report.fieldCount) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
        char message[192];
        snprintf(message, sizeof(message),
                 "uniform block '%.*s' field list mismatch: host fields=%zu, reflected fields=%u",
                 static_cast<int>(blockName.Size()), blockName.Data(), fields.Size(), report.fieldCount);
        return FailWith(impl, ErrorCode::InvalidArgument, message);
#else
        return FailWith(impl, ErrorCode::InvalidArgument, "");
#endif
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
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
                char message[224];
                snprintf(message, sizeof(message),
                         "uniform field '%s' offset mismatch: host=%u, reflected=%u", actual.name,
                         expected.offset, actual.offset);
                return FailWith(impl, ErrorCode::InvalidAlignment, message, static_cast<u32>(i + 1));
#else
                return FailWith(impl, ErrorCode::InvalidAlignment, "", static_cast<u32>(i + 1));
#endif
            }
            if (expected.size != 0 && expected.size != actual.size) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
                char message[224];
                snprintf(message, sizeof(message),
                         "uniform field '%s' size mismatch: host=%u, reflected=%u", actual.name,
                         expected.size, actual.size);
                return FailWith(impl, ErrorCode::InvalidArgument, message, static_cast<u32>(i + 1));
#else
                return FailWith(impl, ErrorCode::InvalidArgument, "", static_cast<u32>(i + 1));
#endif
            }
            break;
        }
        if (!found) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
            char message[192];
            snprintf(message, sizeof(message), "uniform field '%.*s' is not present in reflected block",
                     static_cast<int>(expected.name.Size() > 96u ? 96u : expected.name.Size()),
                     expected.name.Data());
            return FailWith(impl, ErrorCode::NotFound, message, static_cast<u32>(i + 1));
#else
            return FailWith(impl, ErrorCode::NotFound, "", static_cast<u32>(i + 1));
#endif
        }
    }
    for (u32 j = 0; j < report.fieldCount; ++j) {
        if (!matched[j]) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
            char message[192];
            snprintf(message, sizeof(message), "reflected uniform field '%s' is missing from host layout",
                     report.fields[j].name);
            return FailWith(impl, ErrorCode::InvalidArgument, message, j + 1u);
#else
            return FailWith(impl, ErrorCode::InvalidArgument, "", j + 1u);
#endif
        }
    }
    const u32 bindingAlignment = static_cast<u32>(m_contextInfo.uniformBufferOffsetAlignment);
    if (bindingAlignment > 0 && (bufferBindingOffset % bindingAlignment) != 0) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
        char message[224];
        snprintf(message, sizeof(message),
                 "uniform buffer binding offset %u is not aligned to probed UNIFORM_BUFFER_OFFSET_ALIGNMENT=%u",
                 bufferBindingOffset, bindingAlignment);
        return FailWith(impl, ErrorCode::InvalidAlignment, message);
#else
        return FailWith(impl, ErrorCode::InvalidAlignment, "");
#endif
    }
    return Result<void>::Success();
}

#endif // __EMSCRIPTEN__

} // namespace nova::rhi::webgl2
