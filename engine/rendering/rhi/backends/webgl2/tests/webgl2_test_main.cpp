#include "webgl2_test_harness.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#endif

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::rhi::webgl2::test;

namespace {

struct TestState {
    TestAllocator allocator;
    TestContext context;
    Unique<WebGL2Device> device;
    bool oldHandlesArmed = false;
    u32 oldEpoch = 0;
    BufferHandle oldBuffer{};
    TextureHandle oldTexture{};
    TextureViewHandle oldView{};
    SamplerHandle oldSampler{};
    ShaderModuleHandle oldVs{};
    ShaderModuleHandle oldFs{};
    BindGroupLayoutHandle oldLayout{};
    BindGroupHandle oldBindGroup{};
    PipelineLayoutHandle oldPipelineLayout{};
    RenderPipelineHandle oldPipeline{};
    CommandBuffer oldCommandBuffer;
    u8 referencePixels[16 * 16 * 4] = {};
    u32 referenceWidth = 16;
    u32 referenceHeight = 16;
    bool gl11CaseOpen = false;
    bool gl18CaseOpen = false;
    BufferHandle gl18LiveBufferB{};
    RenderPipelineHandle gl18Pipeline{};
    TextureHandle gl18Target{};
    TextureViewHandle gl18TargetView{};
    u32 gl18PollTicks = 0;
};

static TestState g_state;

void PrintDeviceError(const char* where, const Error& error) noexcept {
    const char* source = error.sourceTag.Data() != nullptr ? error.sourceTag.Data() : "";
    const char* message = error.message.Data() != nullptr ? error.message.Data() : "";
    printf("DIAG %s code=%u source=%s message=%s pos=%u\n", where, static_cast<unsigned>(error.code), source,
           message, static_cast<unsigned>(error.position));
}

bool MakeTarget(WebGL2Device& device, u32 width, u32 height, TextureHandle& outTexture,
                TextureViewHandle& outView) noexcept {
    Result<TextureHandle> texture = device.CreateTexture(Texture2DDesc(width, height));
    if (texture.IsErr()) {
        PrintDeviceError("MakeTarget.CreateTexture", texture.GetError());
        return false;
    }
    outTexture = texture.Value();
    Result<TextureViewHandle> view = device.CreateTextureView(outTexture, DefaultViewDesc());
    if (view.IsErr()) {
        PrintDeviceError("MakeTarget.CreateTextureView", view.GetError());
        return false;
    }
    outView = view.Value();
    return true;
}

bool MakeSampledTexture(WebGL2Device& device, u32 width, u32 height, Format format, const u8* pixels, u32 bytesPerRow,
                        TextureHandle& outTexture, TextureViewHandle& outView) noexcept {
    TextureDesc desc = Texture2DDesc(width, height, format, TextureUsage::Sampled | TextureUsage::CopyDst);
    Result<TextureHandle> texture = device.CreateTexture(desc);
    if (texture.IsErr()) {
        PrintDeviceError("MakeSampledTexture.CreateTexture", texture.GetError());
        return false;
    }
    outTexture = texture.Value();
    Result<TextureViewHandle> view = device.CreateTextureView(outTexture, DefaultViewDesc());
    if (view.IsErr()) {
        PrintDeviceError("MakeSampledTexture.CreateTextureView", view.GetError());
        return false;
    }
    outView = view.Value();
    WebGL2TextureUpload upload;
    upload.texture = outTexture;
    upload.width = width;
    upload.height = height;
    upload.depth = 1;
    upload.bytesPerRow = bytesPerRow;
    upload.rowsPerImage = 0;
    const FormatInfo info = GetFormatInfo(format);
    const size_t tight = static_cast<size_t>(width) * info.bytesPerBlock;
    const size_t rowBytes = bytesPerRow == 0 ? tight : bytesPerRow;
    const size_t dataBytes = rowBytes * height;
    Result<void> written = device.WriteTexturePixels(upload, Span<const u8>(pixels, dataBytes));
    if (written.IsErr()) {
        PrintDeviceError("MakeSampledTexture.WriteTexturePixels", written.GetError());
        return false;
    }
    return true;
}

Result<BufferHandle> MakeFloatBuffer(WebGL2Device& device, const float* data, size_t floatCount,
                                     BufferUsage extra = BufferUsage::None) noexcept {
    BufferDesc desc = VertexBufferDesc(floatCount * sizeof(float), extra);
    Result<BufferHandle> buffer = device.CreateBuffer(desc);
    if (buffer.IsErr()) {
        return buffer;
    }
    Result<void> written = device.WriteBuffer(buffer.Value(), 0,
                                              Span<const u8>(reinterpret_cast<const u8*>(data), floatCount * sizeof(float)));
    if (written.IsErr()) {
        return Result<BufferHandle>::Failure(written.GetError());
    }
    return buffer;
}

Result<SamplerHandle> MakeNearestSampler(WebGL2Device& device) noexcept {
    SamplerDesc desc;
    desc.label = StringView("nearest_sampler");
    desc.minFilter = FilterMode::Nearest;
    desc.magFilter = FilterMode::Nearest;
    desc.mipmapFilter = FilterMode::Nearest;
    desc.addressU = AddressMode::ClampToEdge;
    desc.addressV = AddressMode::ClampToEdge;
    desc.addressW = AddressMode::ClampToEdge;
    return device.CreateSampler(desc);
}

void FillSolidRGBA(u8* pixels, u32 width, u32 height, u8 r, u8 g, u8 b, u8 a) noexcept {
    for (u32 i = 0; i < width * height; ++i) {
        pixels[i * 4u + 0u] = r;
        pixels[i * 4u + 1u] = g;
        pixels[i * 4u + 2u] = b;
        pixels[i * 4u + 3u] = a;
    }
}

const float kQuadUV[16] = {
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 1.0f, 1.0f,
};

// Top-left UV quad for sampling zero-flip top-row-first uploaded textures in a legacy non-flipped pass.
const float kQuadUVTopLeft[16] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f,
};

const float kFullPosQuad[8] = {
        -1.0f, -1.0f,
         1.0f, -1.0f,
        -1.0f,  1.0f,
         1.0f,  1.0f,
};

// 4-corner colored quad: BL blue, BR yellow, TL red, TR green.
const float kCornerColorQuad[24] = {
        -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f,
        -1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
};

void CaseGl01(TestContext& context) {
    WebGL2Device* stored = g_state.device.Get();
    (void)stored;
    const AllocatorContext allocator = g_state.allocator.Context();
    WebGL2DeviceDesc desc;
    desc.canvasSelector = StringView("#nova-webgl2-fixture");
    desc.width = 65;
    desc.height = 37;
    desc.depth = true;
    desc.alpha = false;
    desc.antialias = false;
    desc.preserveDrawingBuffer = true;
    String diagnostic(allocator);
    Result<Unique<WebGL2Device>> created = WebGL2Device::Create(allocator, desc, &diagnostic);
    NOVA_GL_CHECK(context, created.IsOk());
    if (created.IsErr()) {
        PrintDeviceError("GL01.Create", created.GetError());
        printf("GL01_DIAGNOSTIC %s\n", diagnostic.View().Data() == nullptr ? "" : diagnostic.View().Data());
        return;
    }
    NOVA_GL_CHECK(context, created.Value().Get() != nullptr);
    g_state.device = static_cast<Unique<WebGL2Device>&&>(created.Value());
    WebGL2Device& device = *g_state.device.Get();
    const WebGL2ContextInfo& info = device.GetContextInfo();
    const Limits& limits = device.GetLimits();
    printf("GL01_VENDOR %s\n", info.vendor);
    printf("GL01_RENDERER %s\n", info.renderer);
    printf("GL01_VERSION %s\n", info.version);
    printf("GL01_GLSL %s\n", info.shadingLanguageVersion);
    printf("GL01_DRAWING_BUFFER %ux%u\n", static_cast<unsigned>(info.drawingBufferWidth),
           static_cast<unsigned>(info.drawingBufferHeight));
    printf("GL01_LIMITS tex2d=%d cube=%d tex3d=%d arrayLayers=%d texUnits=%d vertexTexUnits=%d "
           "combinedUnits=%d colorAttachments=%d drawBuffers=%d vertexAttribs=%d uniformBlockSize=%d "
           "uniformBufferBindings=%d uboOffsetAlignment=%d renderbufferSize=%d samples=%d "
           "varyingVectors=%d vertexUniformVectors=%d fragmentUniformVectors=%d maxElementIndex=%llu "
           "maxElementIndices=%d maxElementVertices=%d\n",
           static_cast<int>(info.maxTextureSize), static_cast<int>(info.maxCubeMapTextureSize),
           static_cast<int>(info.max3DTextureSize), static_cast<int>(info.maxArrayTextureLayers),
           static_cast<int>(info.maxTextureImageUnits), static_cast<int>(info.maxVertexTextureImageUnits),
           static_cast<int>(info.maxCombinedTextureImageUnits), static_cast<int>(info.maxColorAttachments),
           static_cast<int>(info.maxDrawBuffers), static_cast<int>(info.maxVertexAttribs),
           static_cast<int>(info.maxUniformBlockSize), static_cast<int>(info.maxUniformBufferBindings),
           static_cast<int>(info.uniformBufferOffsetAlignment), static_cast<int>(info.maxRenderbufferSize),
           static_cast<int>(info.maxSamples), static_cast<int>(info.maxVaryingVectors),
           static_cast<int>(info.maxVertexUniformVectors), static_cast<int>(info.maxFragmentUniformVectors),
           static_cast<unsigned long long>(info.maxElementIndex), static_cast<int>(info.maxElementIndices),
           static_cast<int>(info.maxElementVertices));
    NOVA_GL_CHECK(context, info.isWebGL2);
    NOVA_GL_CHECK(context, ContainsText(StringView(info.version), "WebGL 2") ||
                                   ContainsText(StringView(info.version), "OpenGL ES 3.0"));
    NOVA_GL_CHECK(context, ContainsText(StringView(info.shadingLanguageVersion), "3.00"));
    NOVA_GL_CHECK(context, strlen(info.vendor) > 0 && strlen(info.version) > 0 &&
                                   strlen(info.shadingLanguageVersion) > 0);
    NOVA_GL_CHECK(context, info.drawingBufferWidth == 65u && info.drawingBufferHeight == 37u);
#if defined(__EMSCRIPTEN__)
    NOVA_GL_CHECK(context, emscripten_set_canvas_element_size(desc.canvasSelector.Data(), 83, 49) == EMSCRIPTEN_RESULT_SUCCESS);
    const WebGL2ContextInfo& resized = device.GetContextInfo();
    NOVA_GL_CHECK(context, resized.drawingBufferWidth == 83u && resized.drawingBufferHeight == 49u);
    NOVA_GL_CHECK(context, emscripten_set_canvas_element_size(desc.canvasSelector.Data(), 65, 37) == EMSCRIPTEN_RESULT_SUCCESS);
    const WebGL2ContextInfo& restored = device.GetContextInfo();
    NOVA_GL_CHECK(context, restored.drawingBufferWidth == 65u && restored.drawingBufferHeight == 37u);
#endif
    NOVA_GL_CHECK(context, info.maxTextureSize > 0 && info.maxCubeMapTextureSize > 0 &&
                                   info.max3DTextureSize > 0 && info.maxArrayTextureLayers > 0 &&
                                   info.maxTextureImageUnits > 0 && info.maxVertexTextureImageUnits > 0 &&
                                   info.maxCombinedTextureImageUnits > 0 && info.maxColorAttachments > 0 &&
                                   info.maxDrawBuffers > 0 && info.maxVertexAttribs > 0 &&
                                   info.maxUniformBlockSize > 0 && info.maxUniformBufferBindings > 0 &&
                                   info.uniformBufferOffsetAlignment > 0 && info.maxRenderbufferSize > 0 &&
                                   info.maxSamples > 0 && info.maxElementIndex > 0 &&
                                   info.maxElementIndices > 0 && info.maxElementVertices > 0);
    NOVA_GL_CHECK(context, IsPowerOfTwoU32(static_cast<u32>(info.uniformBufferOffsetAlignment)));

    NOVA_GL_CHECK(context, device.GetBackendType() == BackendType::WebGL2);
    NOVA_GL_CHECK(context, device.GetTier() == DeviceTier::Tier0);
    NOVA_GL_CHECK(context, device.GetFeatures() == Feature::None);
    NOVA_GL_CHECK(context, limits.maxTextureDimension2D == static_cast<u32>(info.maxTextureSize));
    NOVA_GL_CHECK(context, limits.maxTextureDimension3D == static_cast<u32>(info.max3DTextureSize));
    NOVA_GL_CHECK(context, limits.maxTextureArrayLayers == static_cast<u32>(info.maxArrayTextureLayers));
    NOVA_GL_CHECK(context, limits.maxColorAttachments == static_cast<u32>(info.maxColorAttachments));
    NOVA_GL_CHECK(context, limits.maxVertexAttributes == static_cast<u32>(info.maxVertexAttribs));
    NOVA_GL_CHECK(context, limits.maxBindingsPerBindGroup == static_cast<u32>(info.maxUniformBufferBindings));
    const u32 expectedSampled =
            static_cast<u32>(info.maxTextureImageUnits < info.maxVertexTextureImageUnits
                                     ? info.maxTextureImageUnits
                                     : info.maxVertexTextureImageUnits);
    NOVA_GL_CHECK(context, limits.maxSampledTexturesPerShaderStage == expectedSampled);
    NOVA_GL_CHECK(context, limits.maxBindGroups == kDefaultMaxBindGroups);
    NOVA_GL_CHECK(context,
                  limits.maxBufferSize == static_cast<u64>(info.maxElementIndex) + 1u);
    NOVA_GL_CHECK(context, limits.maxUniformBufferBindingSize == static_cast<u64>(info.maxUniformBlockSize));
    NOVA_GL_CHECK(context, limits.minUniformBufferOffsetAlignment ==
                                   static_cast<u32>(info.uniformBufferOffsetAlignment));
    NOVA_GL_CHECK(context, limits.maxStorageBufferBindingSize == 0 &&
                                   limits.minStorageBufferOffsetAlignment == 0 &&
                                   limits.maxComputeWorkgroupSizeX == 0 && limits.maxPushConstantSize == 0 &&
                                   limits.maxBindlessResources == 0);

    const FormatCapabilities rgba8 = device.GetFormatCapabilities(Format::RGBA8Unorm);
    NOVA_GL_CHECK(context, rgba8.status == CapabilityStatus::Supported && rgba8.renderAttachment &&
                                   rgba8.sampled && rgba8.blendable && rgba8.copySrc && rgba8.copyDst);
    const FormatCapabilities d32 = device.GetFormatCapabilities(Format::D32Float);
    NOVA_GL_CHECK(context, d32.status == CapabilityStatus::Supported && d32.renderAttachment);
    NOVA_GL_CHECK(context, device.GetFormatCapabilities(Format::BGRA8Unorm).status == CapabilityStatus::Unavailable);
    NOVA_GL_CHECK(context, device.GetFormatCapabilities(Format::BC1RGBAUnorm).status == CapabilityStatus::Unavailable);
    NOVA_GL_CHECK(context, device.GetFormatCapabilities(Format::Undefined).status == CapabilityStatus::Unavailable);

    // Context creation failure must return an unavailable error cleanly with no allocation.
    WebGL2DeviceDesc badDesc = desc;
    badDesc.canvasSelector = StringView("#nova-webgl2-missing-fixture");
    String badDiagnostic(allocator);
    const uint64_t activeBefore = g_state.allocator.ActiveBlocks();
    Result<Unique<WebGL2Device>> bad = WebGL2Device::Create(allocator, badDesc, &badDiagnostic);
    NOVA_GL_CHECK(context, bad.IsErr());
    NOVA_GL_CHECK(context, bad.Code() == ErrorCode::UnsupportedPlatform);
    NOVA_GL_CHECK(context, ContainsText(badDiagnostic.View(), "WebGL2 context unavailable"));
    const uint64_t activeAfterDiagnostic = g_state.allocator.ActiveBlocks();
    Result<Unique<WebGL2Device>> badNoDiag = WebGL2Device::Create(allocator, badDesc, nullptr);
    NOVA_GL_CHECK(context, badNoDiag.IsErr());
    NOVA_GL_CHECK(context, g_state.allocator.ActiveBlocks() == activeAfterDiagnostic);
    NOVA_GL_CHECK(context, activeAfterDiagnostic >= activeBefore);

    // Exercise the real default canvas framebuffer and top-left readback.
    ColorF clearColor;
    clearColor.r = 1.0f;
    clearColor.g = 0.0f;
    clearColor.b = 0.0f;
    clearColor.a = 1.0f;
    NOVA_GL_CHECK(context, device.ClearDefaultFramebuffer(clearColor, 1.0f).IsOk());
    const u32 width = info.drawingBufferWidth;
    const u32 height = info.drawingBufferHeight;
    const size_t required = static_cast<size_t>(width) * height * 4u;
    void* memory = allocator.AllocateRaw(required, 8);
    NOVA_GL_CHECK(context, memory != nullptr);
    if (memory != nullptr) {
        Span<u8> pixels(static_cast<u8*>(memory), required);
        const Result<void> read = device.ReadDefaultFramebufferRGBA8TopLeft(pixels);
        NOVA_GL_CHECK(context, read.IsOk());
        if (read.IsOk()) {
            NOVA_GL_CHECK(context, PixelMatches(pixels.Data(), 0, 255, 0, 0, 255, 0));
            NOVA_GL_CHECK(context, PixelMatches(pixels.Data(), static_cast<size_t>(height - 1u) * width + (width - 1u),
                                                255, 0, 0, 255, 0));
        }
        (void)allocator.DeallocateRaw(memory, required, 8);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl10(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    if (quadResult.IsErr()) {
        return;
    }
    float blendQuad[24] = {
            -1.0f, -1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
             1.0f, -1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
            -1.0f,  1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
             1.0f,  1.0f, 0.8f, 0.2f, 0.4f, 0.5f,
    };
    Result<BufferHandle> blendQuadResult = MakeFloatBuffer(device, blendQuad, 24);
    NOVA_GL_CHECK(context, blendQuadResult.IsOk());
    if (blendQuadResult.IsErr()) {
        return;
    }
    VertexBufferLayout bufferLayout{0, 24, false};
    VertexAttribute attributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x4, 8},
    };
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    ColorTargetState blendTarget = MakeColorTarget(Format::RGBA8Unorm, true, BlendFactor::SrcAlpha,
                                                    BlendFactor::OneMinusSrcAlpha, BlendOp::Add, 0x0F,
                                                    BlendFactor::One, BlendFactor::Zero);
    Result<RenderPipelineHandle> blendPipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kSolidVS, kSolidFS, &bufferLayout, 1, attributes, 2, &blendTarget,
            1);
    NOVA_GL_CHECK(context, blendPipelineResult.IsOk());
    if (blendPipelineResult.IsErr()) {
        PrintDeviceError("GL10.BlendPipeline", blendPipelineResult.GetError());
        return;
    }
    const RenderPipelineHandle blendPipeline = blendPipelineResult.Value();
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, targetView));
    ColorF background{0.2f, 0.4f, 0.6f, 1.0f};
    static u8 pixels[8 * 8 * 4];
    auto drawBlend = [&](const char* label) -> bool {
        const Result<void> drawn = DrawFullscreenAndSubmit(
                device, allocator, blendPipeline, BindGroupHandle{}, false, blendQuadResult.Value(), 4, 1, targetView,
                8, 8, background);
        NOVA_GL_CHECK(context, drawn.IsOk());
        if (drawn.IsErr()) {
            PrintDeviceError(label, drawn.GetError());
            return false;
        }
        const Result<void> read = device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
        NOVA_GL_CHECK(context, read.IsOk());
        return read.IsOk();
    };
    NOVA_GL_CHECK(context, drawBlend("GL10.FirstBlend"));
    u8 referencePixel[4];
    memcpy(referencePixel, pixels + (4 * 8 + 4) * 4, 4);
    PrintPixel("GL10_BLEND_REFERENCE", pixels, 4 * 8 + 4);
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 128, 76, 128, 128, 3));
    const WebGL2StateCacheStats firstStats = device.GetStateCacheStats();

    // Repeated identical draw reuses cached blend/depth/cull/program state.
    NOVA_GL_CHECK(context, drawBlend("GL10.SecondBlend"));
    NOVA_GL_CHECK(context, memcmp(referencePixel, pixels + (4 * 8 + 4) * 4, 4) == 0);
    const WebGL2StateCacheStats secondStats = device.GetStateCacheStats();
    NOVA_GL_CHECK(context, secondStats.blendApplies == firstStats.blendApplies);
    NOVA_GL_CHECK(context, secondStats.depthApplies == firstStats.depthApplies);
    NOVA_GL_CHECK(context, secondStats.cullApplies == firstStats.cullApplies);
    NOVA_GL_CHECK(context, secondStats.programApplies == firstStats.programApplies);
    NOVA_GL_CHECK(context, secondStats.blendSkips > firstStats.blendSkips);
    NOVA_GL_CHECK(context, secondStats.depthSkips > firstStats.depthSkips);
    NOVA_GL_CHECK(context, secondStats.cullSkips > firstStats.cullSkips);
    NOVA_GL_CHECK(context, secondStats.programSkips > firstStats.programSkips);
    printf("GL10_CACHE firstBlendApplies=%llu secondBlendApplies=%llu firstSkips=%llu secondSkips=%llu\n",
           static_cast<unsigned long long>(firstStats.blendApplies),
           static_cast<unsigned long long>(secondStats.blendApplies),
           static_cast<unsigned long long>(firstStats.blendSkips),
           static_cast<unsigned long long>(secondStats.blendSkips));

    // External GL mutation corrupts the cached-state draw; explicit
    // InvalidateStateCache() re-applies state and restores the reference.
    device.SimulateExternalGlStateMutationForTest();
    NOVA_GL_CHECK(context, drawBlend("GL10.ExternalMutationNoInvalidate"));
    NOVA_GL_CHECK(context, memcmp(referencePixel, pixels + (4 * 8 + 4) * 4, 4) != 0);
    PrintPixel("GL10_MUTATED_PIXEL", pixels, 4 * 8 + 4);
    device.InvalidateStateCache();
    const WebGL2StateCacheStats invalidatedStats = device.GetStateCacheStats();
    NOVA_GL_CHECK(context, invalidatedStats.invalidations > secondStats.invalidations);
    NOVA_GL_CHECK(context, drawBlend("GL10.AfterInvalidate"));
    NOVA_GL_CHECK(context, memcmp(referencePixel, pixels + (4 * 8 + 4) * 4, 4) == 0);
    const WebGL2StateCacheStats restoredStats = device.GetStateCacheStats();
    NOVA_GL_CHECK(context, restoredStats.blendApplies > invalidatedStats.blendApplies);
    NOVA_GL_CHECK(context, restoredStats.depthApplies > invalidatedStats.depthApplies);
    NOVA_GL_CHECK(context, restoredStats.cullApplies > invalidatedStats.cullApplies);
    NOVA_GL_CHECK(context, restoredStats.programApplies > invalidatedStats.programApplies);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Cull state: clockwise triangle culled with CullMode::Back, visible with None.
    float cwTriangle[18] = {
            -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
    };
    Result<BufferHandle> cwResult = MakeFloatBuffer(device, cwTriangle, 18);
    NOVA_GL_CHECK(context, cwResult.IsOk());
    if (cwResult.IsErr()) {
        return;
    }
    Result<RenderPipelineHandle> cullBackPipeline = MakePipeline(
            device, pipelineLayoutResult.Value(), kSolidVS, kSolidFS, &bufferLayout, 1, attributes, 2, &blendTarget, 1,
            Format::Undefined, CompareOp::Always, false, CullMode::Back, PrimitiveTopology::TriangleList);
    // Use non-blended target for deterministic visibility check.
    ColorTargetState opaqueTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> cullBack = MakePipeline(
            device, pipelineLayoutResult.Value(), kSolidVS, kSolidFS, &bufferLayout, 1, attributes, 2, &opaqueTarget,
            1, Format::Undefined, CompareOp::Always, false, CullMode::Back, PrimitiveTopology::TriangleList);
    Result<RenderPipelineHandle> cullNone = MakePipeline(
            device, pipelineLayoutResult.Value(), kSolidVS, kSolidFS, &bufferLayout, 1, attributes, 2, &opaqueTarget,
            1, Format::Undefined, CompareOp::Always, false, CullMode::None, PrimitiveTopology::TriangleList);
    NOVA_GL_CHECK(context, cullBackPipeline.IsOk() && cullBack.IsOk() && cullNone.IsOk());
    if (cullBack.IsErr() || cullNone.IsErr()) {
        PrintDeviceError("GL10.CullPipelines", cullBack.IsErr() ? cullBack.GetError() : cullNone.GetError());
        return;
    }
    TextureHandle cullTarget{};
    TextureViewHandle cullTargetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, cullTarget, cullTargetView));
    ColorF black{0.0f, 0.0f, 0.0f, 1.0f};
    static u8 cullPixels[16 * 16 * 4];
    auto drawCull = [&](RenderPipelineHandle pipeline, const char* label) -> bool {
        Result<CommandEncoder> encResult = BeginColorPass(device, allocator, cullTargetView, 16, 16, black);
        NOVA_GL_CHECK(context, encResult.IsOk());
        if (encResult.IsErr()) {
            return false;
        }
        CommandEncoder encoder = static_cast<CommandEncoder&&>(encResult.Value());
        ViewportRect viewport{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f};
        Rect2D scissor{0, 0, 16, 16};
        Result<void> step = encoder.SetPipeline(pipeline);
        if (step.IsOk()) step = encoder.SetVertexBuffer(0, cwResult.Value(), 0);
        if (step.IsOk()) step = encoder.SetViewport(viewport);
        if (step.IsOk()) step = encoder.SetScissor(scissor);
        if (step.IsOk()) step = encoder.Draw(3, 1, 0, 0);
        if (step.IsOk()) step = encoder.EndRenderPass();
        NOVA_GL_CHECK(context, step.IsOk());
        if (step.IsErr()) {
            PrintDeviceError(label, step.GetError());
            return false;
        }
        const Result<void> submitted = FinishAndSubmit(device, encoder);
        NOVA_GL_CHECK(context, submitted.IsOk());
        if (submitted.IsErr()) {
            PrintDeviceError(label, submitted.GetError());
            return false;
        }
        const Result<void> read =
                device.ReadTextureRGBA8TopLeft(cullTarget, 0, Span<u8>(cullPixels, sizeof(cullPixels)));
        NOVA_GL_CHECK(context, read.IsOk());
        return read.IsOk();
    };
    const WebGL2StateCacheStats cullStatsBefore = device.GetStateCacheStats();
    NOVA_GL_CHECK(context, drawCull(cullBack.Value(), "GL10.CullBack"));
    NOVA_GL_CHECK(context, PixelMatches(cullPixels, 12 * 16 + 4, 0, 0, 0, 255, 0));
    PrintPixel("GL10_CULL_BACK_SAMPLE", cullPixels, 12 * 16 + 4);
    NOVA_GL_CHECK(context, drawCull(cullNone.Value(), "GL10.CullNone"));
    NOVA_GL_CHECK(context, PixelMatches(cullPixels, 12 * 16 + 4, 0, 255, 0, 255, 1));
    PrintPixel("GL10_CULL_NONE_SAMPLE", cullPixels, 12 * 16 + 4);
    const WebGL2StateCacheStats cullStatsAfter = device.GetStateCacheStats();
    NOVA_GL_CHECK(context, cullStatsAfter.cullApplies >= cullStatsBefore.cullApplies + 2u);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl11BeginLoss(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    g_state.oldEpoch = device.GetEpoch();
    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    if (quadResult.IsErr()) {
        return;
    }
    g_state.oldBuffer = quadResult.Value();
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, target, targetView));
    g_state.oldTexture = target;
    g_state.oldView = targetView;
    Result<SamplerHandle> samplerResult = MakeNearestSampler(device);
    NOVA_GL_CHECK(context, samplerResult.IsOk());
    if (samplerResult.IsOk()) {
        g_state.oldSampler = samplerResult.Value();
    }
    ShaderModuleDesc vsDesc = MakeShaderDesc(ShaderStage::Vertex, StringView(kFullUVVS));
    ShaderModuleDesc fsDesc = MakeShaderDesc(ShaderStage::Fragment, StringView(kQuadrantFS));
    Result<ShaderModuleHandle> vs = device.CreateShaderModule(vsDesc);
    Result<ShaderModuleHandle> fs = device.CreateShaderModule(fsDesc);
    NOVA_GL_CHECK(context, vs.IsOk() && fs.IsOk());
    if (vs.IsErr() || fs.IsErr() || samplerResult.IsErr()) {
        PrintDeviceError("GL11.Shaders", vs.IsErr() ? vs.GetError() : fs.GetError());
        return;
    }
    g_state.oldVs = vs.Value();
    g_state.oldFs = fs.Value();
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    g_state.oldPipelineLayout = pipelineLayoutResult.Value();
    VertexBufferLayout bufferLayout{0, 16, false};
    VertexAttribute attributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    RenderPipelineDesc pipelineDesc;
    pipelineDesc.label = StringView("gl11_reference_pipeline");
    pipelineDesc.layout = g_state.oldPipelineLayout;
    pipelineDesc.vertexShader = g_state.oldVs;
    pipelineDesc.fragmentShader = g_state.oldFs;
    pipelineDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&bufferLayout, 1);
    pipelineDesc.vertexLayout.attributes = Span<const VertexAttribute>(attributes, 2);
    pipelineDesc.primitive.topology = PrimitiveTopology::TriangleStrip;
    pipelineDesc.primitive.cullMode = CullMode::None;
    pipelineDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1);
    pipelineDesc.sampleCount = 1;
    Result<RenderPipelineHandle> pipelineResult = device.CreateRenderPipeline(pipelineDesc);
    NOVA_GL_CHECK(context, pipelineResult.IsOk());
    if (pipelineResult.IsErr()) {
        PrintDeviceError("GL11.Pipeline", pipelineResult.GetError());
        return;
    }
    g_state.oldPipeline = pipelineResult.Value();
    BindingLayoutEntry bindLayoutEntries[2] = {
            {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {1, BindingType::Sampler, ShaderStage::Fragment, 1},
    };
    Result<BindGroupLayoutHandle> bindLayoutResult = MakeLayout(device, 0, bindLayoutEntries, 2);
    NOVA_GL_CHECK(context, bindLayoutResult.IsOk());
    if (bindLayoutResult.IsErr()) {
        return;
    }
    g_state.oldLayout = bindLayoutResult.Value();
    BindGroupEntry bindEntries[2] = {
            {0, BindGroupResource::FromTextureView(g_state.oldView)},
            {1, BindGroupResource::FromSampler(g_state.oldSampler)},
    };
    Result<BindGroupHandle> bindGroupResult = MakeBindGroup(device, g_state.oldLayout, bindEntries, 2);
    NOVA_GL_CHECK(context, bindGroupResult.IsOk());
    if (bindGroupResult.IsErr()) {
        PrintDeviceError("GL11.BindGroup", bindGroupResult.GetError());
        return;
    }
    g_state.oldBindGroup = bindGroupResult.Value();

    ColorF black{0.0f, 0.0f, 0.0f, 1.0f};
    Result<CommandEncoder> encoderResult = BeginColorPass(device, allocator, g_state.oldView, 16, 16, black);
    NOVA_GL_CHECK(context, encoderResult.IsOk());
    if (encoderResult.IsErr()) {
        return;
    }
    CommandBuffer referenceCommand;
    {
        CommandEncoder encoder = static_cast<CommandEncoder&&>(encoderResult.Value());
        ViewportRect viewport{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f};
        Rect2D scissor{0, 0, 16, 16};
        Result<void> step = encoder.SetPipeline(g_state.oldPipeline);
        if (step.IsOk()) step = encoder.SetVertexBuffer(0, g_state.oldBuffer, 0);
        if (step.IsOk()) step = encoder.SetViewport(viewport);
        if (step.IsOk()) step = encoder.SetScissor(scissor);
        if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
        if (step.IsOk()) step = encoder.EndRenderPass();
        NOVA_GL_CHECK(context, step.IsOk());
        if (step.IsErr()) {
            return;
        }
        Result<CommandBuffer> finished = encoder.Finish();
        NOVA_GL_CHECK(context, finished.IsOk());
        if (finished.IsErr()) {
            return;
        }
        referenceCommand = static_cast<CommandBuffer&&>(finished.Value());
    }
    Result<SubmissionToken> submitted = device.Submit(referenceCommand);
    NOVA_GL_CHECK(context, submitted.IsOk());
    if (submitted.IsErr()) {
        PrintDeviceError("GL11.ReferenceSubmit", submitted.GetError());
        return;
    }
    g_state.oldCommandBuffer = static_cast<CommandBuffer&&>(referenceCommand);
    const Result<void> refRead = device.ReadTextureRGBA8TopLeft(
            g_state.oldTexture, 0, Span<u8>(g_state.referencePixels, sizeof(g_state.referencePixels)));
    NOVA_GL_CHECK(context, refRead.IsOk());
    if (refRead.IsOk()) {
        PrintPixel("GL11_REF_TL", g_state.referencePixels, 0);
        PrintPixel("GL11_REF_TR", g_state.referencePixels, 15);
        PrintPixel("GL11_REF_BL", g_state.referencePixels, 15 * 16);
        PrintPixel("GL11_REF_BR", g_state.referencePixels, 15 * 16 + 15);
        NOVA_GL_CHECK(context, PixelMatches(g_state.referencePixels, 0, 255, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(g_state.referencePixels, 15, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(g_state.referencePixels, 15 * 16, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(g_state.referencePixels, 15 * 16 + 15, 255, 255, 0, 255, 0));
    }
    NOVA_GL_CHECK(context, device.GetBufferDesc(g_state.oldBuffer).IsOk());
    NOVA_GL_CHECK(context, device.GetRenderPipelineInfo(g_state.oldPipeline).IsOk());

    // Trigger real WEBGL_lose_context; old epoch handles are invalidated.
    Result<void> lost = device.TriggerContextLossForTest();
    NOVA_GL_CHECK(context, lost.IsOk());
    if (lost.IsErr()) {
        PrintDeviceError("GL11.TriggerLoss", lost.GetError());
        return;
    }
    NOVA_GL_CHECK(context, device.IsContextLost());
    NOVA_GL_CHECK(context, device.IsLost());
    NOVA_GL_CHECK(context, device.LostReason() == ErrorCode::DeviceLost);
    NOVA_GL_CHECK(context, device.GetContextInfo().contextLost);
    NOVA_GL_CHECK(context, device.GetEpoch() != g_state.oldEpoch);
    Result<NormalizedBufferDesc> oldBufferDesc = device.GetBufferDesc(g_state.oldBuffer);
    NOVA_GL_CHECK(context, oldBufferDesc.IsErr() && oldBufferDesc.Code() == ErrorCode::CrossContext);
    Result<NormalizedTextureDesc> oldTextureDesc = device.GetTextureDesc(g_state.oldTexture);
    NOVA_GL_CHECK(context, oldTextureDesc.IsErr() && oldTextureDesc.Code() == ErrorCode::CrossContext);
    const Result<TextureHandle> oldViewTexture = device.GetTextureViewTexture(g_state.oldView);
    NOVA_GL_CHECK(context, oldViewTexture.IsErr());
    const Result<NormalizedTextureViewDesc> oldViewDesc = device.GetTextureViewDesc(g_state.oldView);
    NOVA_GL_CHECK(context, oldViewDesc.IsErr());
    const Result<ShaderStage> oldShaderStage = device.GetShaderStage(g_state.oldVs);
    NOVA_GL_CHECK(context, oldShaderStage.IsErr());
    const Result<const RenderPipelineInfo*> oldPipelineInfo = device.GetRenderPipelineInfo(g_state.oldPipeline);
    NOVA_GL_CHECK(context, oldPipelineInfo.IsErr());
    const Result<BindGroupLayoutHandle> oldGroupLayout = device.GetBindGroupLayoutHandle(g_state.oldBindGroup);
    NOVA_GL_CHECK(context, oldGroupLayout.IsErr());
    const Result<u32> oldGroupIndex = device.GetBindGroupGroup(g_state.oldBindGroup);
    NOVA_GL_CHECK(context, oldGroupIndex.IsErr());
    const Result<const Array<NormalizedBindGroupEntry>*> oldGroupEntries = device.GetBindGroupEntries(g_state.oldBindGroup);
    NOVA_GL_CHECK(context, oldGroupEntries.IsErr());
    const Result<u32> oldLayoutGroups = device.GetPipelineLayoutGroupCount(g_state.oldPipelineLayout);
    NOVA_GL_CHECK(context, oldLayoutGroups.IsErr());
    const Result<BindGroupLayoutHandle> oldLayoutGroup = device.GetPipelineLayoutGroup(g_state.oldPipelineLayout, 0);
    NOVA_GL_CHECK(context, oldLayoutGroup.IsErr());
    const Result<SubmissionToken> oldSubmit = device.Submit(g_state.oldCommandBuffer);
    NOVA_GL_CHECK(context, oldSubmit.IsErr());
    BufferDesc tempDesc;
    tempDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    tempDesc.memory = MemoryType::Auto;
    tempDesc.size = 16;
    const Result<BufferHandle> whileLost = device.CreateBuffer(tempDesc);
    NOVA_GL_CHECK(context, whileLost.IsErr() && whileLost.Code() == ErrorCode::DeviceLost);
    g_state.oldHandlesArmed = true;
    printf("GL11_PHASE1_LOST oldEpoch=%u newEpoch=%u lostFlag=%d\n", static_cast<unsigned>(g_state.oldEpoch),
           static_cast<unsigned>(device.GetEpoch()), device.IsContextLost() ? 1 : 0);
}

void CaseGl11Restore(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    NOVA_GL_CHECK(context, g_state.oldHandlesArmed);
    if (devicePtr == nullptr || !g_state.oldHandlesArmed) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    Result<void> restored = device.FinishContextRestoreForTest();
    NOVA_GL_CHECK(context, restored.IsOk());
    if (restored.IsErr()) {
        PrintDeviceError("GL11.FinishRestore", restored.GetError());
        return;
    }
    NOVA_GL_CHECK(context, !device.IsContextLost());
    NOVA_GL_CHECK(context, !device.IsLost());
    NOVA_GL_CHECK(context, device.LostReason() == ErrorCode::Ok);
    const WebGL2ContextInfo& info = device.GetContextInfo();
    NOVA_GL_CHECK(context, !info.contextLost);
    NOVA_GL_CHECK(context, info.isWebGL2);
    NOVA_GL_CHECK(context, info.contextGeneration > 1u);
    NOVA_GL_CHECK(context, device.GetEpoch() != g_state.oldEpoch);
    NOVA_GL_CHECK(context, info.maxTextureSize > 0 && info.maxUniformBlockSize > 0 &&
                                   info.uniformBufferOffsetAlignment > 0);
    printf("GL11_RESTORED_INFO generation=%u epoch=%u renderer=%s version=%s\n",
           static_cast<unsigned>(info.contextGeneration), static_cast<unsigned>(device.GetEpoch()), info.renderer,
           info.version);

    // Every pre-loss handle remains rejected with CrossContext after restoration.
    Result<NormalizedBufferDesc> oldBufferDesc = device.GetBufferDesc(g_state.oldBuffer);
    NOVA_GL_CHECK(context, oldBufferDesc.IsErr() && oldBufferDesc.Code() == ErrorCode::CrossContext);
    Result<NormalizedTextureDesc> oldTextureDesc = device.GetTextureDesc(g_state.oldTexture);
    NOVA_GL_CHECK(context, oldTextureDesc.IsErr() && oldTextureDesc.Code() == ErrorCode::CrossContext);
    NOVA_GL_CHECK(context, device.GetTextureViewTexture(g_state.oldView).IsErr());
    NOVA_GL_CHECK(context, device.GetTextureViewDesc(g_state.oldView).IsErr());
    NOVA_GL_CHECK(context, device.GetShaderStage(g_state.oldVs).IsErr());
    NOVA_GL_CHECK(context, device.GetShaderStage(g_state.oldFs).IsErr());
    NOVA_GL_CHECK(context, device.GetRenderPipelineInfo(g_state.oldPipeline).IsErr());
    NOVA_GL_CHECK(context, device.GetBindGroupLayoutHandle(g_state.oldBindGroup).IsErr());
    NOVA_GL_CHECK(context, device.GetBindGroupGroup(g_state.oldBindGroup).IsErr());
    NOVA_GL_CHECK(context, device.GetPipelineLayoutGroupCount(g_state.oldPipelineLayout).IsErr());
    const Result<SubmissionToken> oldSubmit = device.Submit(g_state.oldCommandBuffer);
    NOVA_GL_CHECK(context, oldSubmit.IsErr());
    if (oldSubmit.IsErr()) {
        NOVA_GL_CHECK(context, oldSubmit.Code() == ErrorCode::CrossContext);
    }

    // New handles use the new epoch; rebuild the reference scene and compare pixels exactly.
    BufferDesc newBufferDesc;
    newBufferDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    newBufferDesc.memory = MemoryType::Auto;
    newBufferDesc.size = 16;
    Result<BufferHandle> newBuffer = device.CreateBuffer(newBufferDesc);
    NOVA_GL_CHECK(context, newBuffer.IsOk());
    if (newBuffer.IsErr()) {
        return;
    }
    NOVA_GL_CHECK(context, newBuffer.Value().DeviceEpoch() == device.GetEpoch());
    NOVA_GL_CHECK(context, newBuffer.Value().DeviceEpoch() != g_state.oldEpoch);

    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, target, targetView));
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (quadResult.IsErr() || pipelineLayoutResult.IsErr()) {
        return;
    }
    VertexBufferLayout bufferLayout{0, 16, false};
    VertexAttribute attributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> pipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kFullUVVS, kQuadrantFS, &bufferLayout, 1, attributes, 2,
            &colorTarget, 1);
    NOVA_GL_CHECK(context, pipelineResult.IsOk());
    if (pipelineResult.IsErr()) {
        PrintDeviceError("GL11.RestoredPipeline", pipelineResult.GetError());
        return;
    }
    ColorF black{0.0f, 0.0f, 0.0f, 1.0f};
    const WebGL2StateCacheStats cacheBeforeRestoreDraw = device.GetStateCacheStats();
    const Result<void> drawn = DrawFullscreenAndSubmit(
            device, allocator, pipelineResult.Value(), BindGroupHandle{}, false, quadResult.Value(), 4, 1, targetView,
            16, 16, black);
    NOVA_GL_CHECK(context, drawn.IsOk());
    if (drawn.IsErr()) {
        PrintDeviceError("GL11.RestoredDraw", drawn.GetError());
    }
    const WebGL2StateCacheStats cacheAfterRestoreDraw = device.GetStateCacheStats();
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.programApplies > cacheBeforeRestoreDraw.programApplies);
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.vaoApplies > cacheBeforeRestoreDraw.vaoApplies);
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.blendApplies > cacheBeforeRestoreDraw.blendApplies);
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.depthApplies > cacheBeforeRestoreDraw.depthApplies);
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.cullApplies > cacheBeforeRestoreDraw.cullApplies);
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.scissorApplies > cacheBeforeRestoreDraw.scissorApplies);
    NOVA_GL_CHECK(context, cacheAfterRestoreDraw.viewportApplies > cacheBeforeRestoreDraw.viewportApplies);
    static u8 restoredPixels[16 * 16 * 4];
    const Result<void> read = device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(restoredPixels, sizeof(restoredPixels)));
    NOVA_GL_CHECK(context, read.IsOk());
    if (read.IsOk()) {
        PrintPixel("GL11_RESTORED_TL", restoredPixels, 0);
        PrintPixel("GL11_RESTORED_TR", restoredPixels, 15);
        PrintPixel("GL11_RESTORED_BL", restoredPixels, 15 * 16);
        PrintPixel("GL11_RESTORED_BR", restoredPixels, 15 * 16 + 15);
        const bool identical = memcmp(restoredPixels, g_state.referencePixels, sizeof(restoredPixels)) == 0;
        printf("GL11_RESTORED_PIXELS_MATCH=%d\n", identical ? 1 : 0);
        NOVA_GL_CHECK(context, identical);
        NOVA_GL_CHECK(context, PixelMatches(restoredPixels, 0, 255, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(restoredPixels, 15, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(restoredPixels, 15 * 16, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(restoredPixels, 15 * 16 + 15, 255, 255, 0, 255, 0));
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl02(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    (void)allocator;
    BufferDesc desc;
    desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst | BufferUsage::CopySrc;
    desc.memory = MemoryType::Auto;
    desc.size = 64;
    Result<BufferHandle> created = device.CreateBuffer(desc);
    NOVA_GL_CHECK(context, created.IsOk());
    if (created.IsErr()) {
        PrintDeviceError("GL02.CreateBuffer", created.GetError());
        return;
    }
    const BufferHandle buffer = created.Value();
    u8 initial[16];
    for (u32 i = 0; i < 16u; ++i) {
        initial[i] = static_cast<u8>(0x10u + i);
    }
    NOVA_GL_CHECK(context, device.WriteBuffer(buffer, 0, Span<const u8>(initial, 16)).IsOk());
    u8 read[64] = {};
    NOVA_GL_CHECK(context, device.ReadBufferRange(buffer, 0, 16, Span<u8>(read, 16)).IsOk());
    NOVA_GL_CHECK(context, memcmp(read, initial, 16) == 0);
    u8 sub[16];
    for (u32 i = 0; i < 16u; ++i) {
        sub[i] = static_cast<u8>(0xA0u + i);
    }
    NOVA_GL_CHECK(context, device.WriteBuffer(buffer, 16, Span<const u8>(sub, 16)).IsOk());
    NOVA_GL_CHECK(context, device.ReadBufferRange(buffer, 0, 32, Span<u8>(read, 32)).IsOk());
    NOVA_GL_CHECK(context, memcmp(read, initial, 16) == 0);
    NOVA_GL_CHECK(context, memcmp(read + 16, sub, 16) == 0);
    NOVA_GL_CHECK(context, device.ReadBufferRange(buffer, 0, 16, Span<u8>(read, 8)).IsErr());
    NOVA_GL_CHECK(context, device.ReadBufferRange(buffer, 48, 32, Span<u8>(read, 32)).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

#if defined(__EMSCRIPTEN__)
    const size_t heapBefore = static_cast<size_t>(EM_ASM_INT({ return HEAPU8.length; }));
    const size_t request = 96u * 1024u * 1024u;
    void* heapBlockRaw = malloc(request);
    volatile unsigned char* heapBlock = static_cast<volatile unsigned char*>(heapBlockRaw);
    if (heapBlock != nullptr) {
        for (size_t offset = 0; offset < request; offset += 4096u) {
            heapBlock[offset] = static_cast<unsigned char>(0x5Au + (offset & 0x0Fu));
        }
    }
    const size_t heapAfter = static_cast<size_t>(EM_ASM_INT({ return HEAPU8.length; }));
    printf("GL02_HEAP_GROWTH before=%zu after=%zu grew=%d\n", heapBefore, heapAfter,
           heapAfter > heapBefore ? 1 : 0);
    NOVA_GL_CHECK(context, heapBlock != nullptr);
    NOVA_GL_CHECK(context, heapAfter > heapBefore);
    if (heapBlockRaw != nullptr) {
        free(heapBlockRaw);
    }
    u8 post[16];
    for (u32 i = 0; i < 16u; ++i) {
        post[i] = static_cast<u8>(0x30u + i);
    }
    NOVA_GL_CHECK(context, device.WriteBuffer(buffer, 32, Span<const u8>(post, 16)).IsOk());
    NOVA_GL_CHECK(context, device.ReadBufferRange(buffer, 0, 48, Span<u8>(read, 48)).IsOk());
    NOVA_GL_CHECK(context, memcmp(read, initial, 16) == 0);
    NOVA_GL_CHECK(context, memcmp(read + 16, sub, 16) == 0);
    NOVA_GL_CHECK(context, memcmp(read + 32, post, 16) == 0);
    // A second 2D texture upload after heap growth proves pointer refresh.
    TextureHandle heapTex{};
    TextureViewHandle heapView{};
    u8 heapPixels[16];
    FillSolidRGBA(heapPixels, 2, 2, 10, 20, 30, 255);
    NOVA_GL_CHECK(context, MakeSampledTexture(device, 2, 2, Format::RGBA8Unorm, heapPixels, 0, heapTex, heapView));
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
#endif
}

void CaseGl03(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    Result<SamplerHandle> samplerResult = MakeNearestSampler(device);
    NOVA_GL_CHECK(context, samplerResult.IsOk());
    if (samplerResult.IsErr()) {
        return;
    }
    const SamplerHandle sampler = samplerResult.Value();
    Result<BufferHandle> quadBufferResult = MakeFloatBuffer(device, kQuadUVTopLeft, 16);
    NOVA_GL_CHECK(context, quadBufferResult.IsOk());
    if (quadBufferResult.IsErr()) {
        return;
    }
    const BufferHandle quadBuffer = quadBufferResult.Value();
    VertexBufferLayout bufferLayout{0, 16, false};
    VertexAttribute attributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    BindingLayoutEntry layoutEntries[2] = {
            {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {1, BindingType::Sampler, ShaderStage::Fragment, 1},
    };
    Result<BindGroupLayoutHandle> layoutResult = MakeLayout(device, 0, layoutEntries, 2);
    NOVA_GL_CHECK(context, layoutResult.IsOk());
    if (layoutResult.IsErr()) {
        PrintDeviceError("GL03.MakeLayout", layoutResult.GetError());
        return;
    }
    const BindGroupLayoutHandle layout = layoutResult.Value();
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, &layout, 1);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    const PipelineLayoutHandle pipelineLayout = pipelineLayoutResult.Value();
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> r8PipelineResult =
            MakePipeline(device, pipelineLayout, kFullUVVS, kTexturedR8FS, &bufferLayout, 1, attributes, 2,
                         &colorTarget, 1);
    NOVA_GL_CHECK(context, r8PipelineResult.IsOk());
    Result<RenderPipelineHandle> colorPipelineResult =
            MakePipeline(device, pipelineLayout, kFullUVVS, kTexturedColorFS, &bufferLayout, 1, attributes, 2,
                         &colorTarget, 1);
    NOVA_GL_CHECK(context, colorPipelineResult.IsOk());
    if (r8PipelineResult.IsErr() || colorPipelineResult.IsErr()) {
        PrintDeviceError("GL03.MakePipeline", r8PipelineResult.IsErr() ? r8PipelineResult.GetError()
                                                                       : colorPipelineResult.GetError());
        return;
    }
    const RenderPipelineHandle r8Pipeline = r8PipelineResult.Value();
    const RenderPipelineHandle colorPipeline = colorPipelineResult.Value();
    ColorF black;
    black.r = 0.0f;
    black.g = 0.0f;
    black.b = 0.0f;
    black.a = 1.0f;

    // 5x5 R8 odd row width (5 bytes/row): requires UNPACK_ALIGNMENT=1.
    {
        static u8 pixels[5 * 5 * 4];
        TextureHandle texture{};
        TextureViewHandle view{};
        u8 pattern[25];
        for (u32 row = 0; row < 5u; ++row) {
            for (u32 col = 0; col < 5u; ++col) {
                pattern[row * 5u + col] = static_cast<u8>(row * 10u + col + 1u);
            }
        }
        NOVA_GL_CHECK(context, MakeSampledTexture(device, 5, 5, Format::R8Unorm, pattern, 0, texture, view));
        NOVA_GL_CHECK(context, device.LastUnpackAlignment() == 1u);
        BindGroupEntry entries[2] = {
                {0, BindGroupResource::FromTextureView(view)},
                {1, BindGroupResource::FromSampler(sampler)},
        };
        Result<BindGroupHandle> group = MakeBindGroup(device, layout, entries, 2);
        NOVA_GL_CHECK(context, group.IsOk());
        TextureHandle target{};
        TextureViewHandle targetView{};
        NOVA_GL_CHECK(context, MakeTarget(device, 5, 5, target, targetView));
        if (group.IsOk()) {
            const Result<void> drawn = DrawFullscreenAndSubmit(
                    device, allocator, r8Pipeline, group.Value(), true, quadBuffer, 4, 1, targetView, 5, 5, black);
            NOVA_GL_CHECK(context, drawn.IsOk());
            if (drawn.IsErr()) {
                PrintDeviceError("GL03.DrawR8_5x5", drawn.GetError());
            }
            const Result<void> read =
                    device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
            NOVA_GL_CHECK(context, read.IsOk());
            if (read.IsOk()) {
                for (u32 row = 0; row < 5u; ++row) {
                    for (u32 col = 0; col < 5u; ++col) {
                        const u8 expected = pattern[row * 5u + col];
                        NOVA_GL_CHECK(context,
                                      PixelMatches(pixels, row * 5u + col, expected, 128, 128, 255, 1));
                    }
                }
                PrintPixel("GL03_R8_5x5_TL", pixels, 0);
                PrintPixel("GL03_R8_5x5_BR", pixels, 24);
            }
        }
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 7x3 R8 odd row width (7 bytes/row).
    {
        static u8 pixels[7 * 3 * 4];
        TextureHandle texture{};
        TextureViewHandle view{};
        u8 pattern[21];
        for (u32 row = 0; row < 3u; ++row) {
            for (u32 col = 0; col < 7u; ++col) {
                pattern[row * 7u + col] = static_cast<u8>(row * 20u + col * 3u + 1u);
            }
        }
        NOVA_GL_CHECK(context, MakeSampledTexture(device, 7, 3, Format::R8Unorm, pattern, 0, texture, view));
        NOVA_GL_CHECK(context, device.LastUnpackAlignment() == 1u);
        BindGroupEntry entries[2] = {
                {0, BindGroupResource::FromTextureView(view)},
                {1, BindGroupResource::FromSampler(sampler)},
        };
        Result<BindGroupHandle> group = MakeBindGroup(device, layout, entries, 2);
        NOVA_GL_CHECK(context, group.IsOk());
        TextureHandle target{};
        TextureViewHandle targetView{};
        NOVA_GL_CHECK(context, MakeTarget(device, 7, 3, target, targetView));
        if (group.IsOk()) {
            const Result<void> drawn = DrawFullscreenAndSubmit(
                    device, allocator, r8Pipeline, group.Value(), true, quadBuffer, 4, 1, targetView, 7, 3, black);
            NOVA_GL_CHECK(context, drawn.IsOk());
            if (drawn.IsErr()) {
                PrintDeviceError("GL03.DrawR8_7x3", drawn.GetError());
            }
            const Result<void> read =
                    device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
            NOVA_GL_CHECK(context, read.IsOk());
            if (read.IsOk()) {
                for (u32 row = 0; row < 3u; ++row) {
                    for (u32 col = 0; col < 7u; ++col) {
                        const u8 expected = pattern[row * 7u + col];
                        NOVA_GL_CHECK(context,
                                      PixelMatches(pixels, row * 7u + col, expected, 128, 128, 255, 1));
                    }
                }
            }
        }
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // Subsequent RGBA8 upload must explicitly reset UNPACK_ALIGNMENT to 4.
    {
        static u8 pixels[2 * 2 * 4];
        TextureHandle texture{};
        TextureViewHandle view{};
        u8 pattern[16] = {
                255, 0, 0, 255,    0, 255, 0, 255,
                0, 0, 255, 255,    255, 255, 0, 255,
        };
        NOVA_GL_CHECK(context, MakeSampledTexture(device, 2, 2, Format::RGBA8Unorm, pattern, 0, texture, view));
        NOVA_GL_CHECK(context, device.LastUnpackAlignment() == 4u);
        BindGroupEntry entries[2] = {
                {0, BindGroupResource::FromTextureView(view)},
                {1, BindGroupResource::FromSampler(sampler)},
        };
        Result<BindGroupHandle> group = MakeBindGroup(device, layout, entries, 2);
        NOVA_GL_CHECK(context, group.IsOk());
        TextureHandle target{};
        TextureViewHandle targetView{};
        NOVA_GL_CHECK(context, MakeTarget(device, 2, 2, target, targetView));
        if (group.IsOk()) {
            const Result<void> drawn = DrawFullscreenAndSubmit(
                    device, allocator, colorPipeline, group.Value(), true, quadBuffer, 4, 1, targetView, 2, 2, black);
            NOVA_GL_CHECK(context, drawn.IsOk());
            if (drawn.IsErr()) {
                PrintDeviceError("GL03.DrawRGBA8", drawn.GetError());
            }
            const Result<void> read =
                    device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
            NOVA_GL_CHECK(context, read.IsOk());
            if (read.IsOk()) {
                NOVA_GL_CHECK(context, memcmp(pixels, pattern, 16) == 0);
                PrintPixel("GL03_RGBA8_TL", pixels, 0);
                PrintPixel("GL03_RGBA8_BR", pixels, 3);
            }
        }
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }
}

void CaseGl04(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    TextureHandle color{};
    TextureViewHandle colorView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 65, 37, color, colorView));
    TextureDesc depthDesc = Texture2DDesc(65, 37, Format::D32Float, TextureUsage::DepthStencilAttachment);
    Result<TextureHandle> depthResult = device.CreateTexture(depthDesc);
    NOVA_GL_CHECK(context, depthResult.IsOk());
    if (depthResult.IsErr()) {
        PrintDeviceError("GL04.DepthTexture", depthResult.GetError());
        return;
    }
    TextureHandle depth = depthResult.Value();
    Result<TextureViewHandle> depthViewResult =
            device.CreateTextureView(depth, DefaultViewDesc(TextureAspect::Depth));
    NOVA_GL_CHECK(context, depthViewResult.IsOk());
    if (depthViewResult.IsErr()) {
        PrintDeviceError("GL04.DepthView", depthViewResult.GetError());
        return;
    }
    TextureViewHandle depthView = depthViewResult.Value();
    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    if (quadResult.IsErr()) {
        return;
    }
    const BufferHandle quad = quadResult.Value();
    VertexBufferLayout bufferLayout{0, 16, false};
    VertexAttribute attributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    Result<PipelineLayoutHandle> pipelineLayout = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pipelineLayout.IsOk());
    if (pipelineLayout.IsErr()) {
        return;
    }
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> pipeline = MakePipeline(
            device, pipelineLayout.Value(), kFullUVVS, kQuadrantFS, &bufferLayout, 1, attributes, 2, &colorTarget, 1,
            Format::D32Float, CompareOp::Less, true);
    NOVA_GL_CHECK(context, pipeline.IsOk());
    if (pipeline.IsErr()) {
        PrintDeviceError("GL04.Pipeline", pipeline.GetError());
        return;
    }
    ColorF clearColor;
    clearColor.r = 0.1f;
    clearColor.g = 0.2f;
    clearColor.b = 0.3f;
    clearColor.a = 1.0f;
    const Result<void> drawn = DrawFullscreenAndSubmit(
            device, allocator, pipeline.Value(), BindGroupHandle{}, false, quad, 4, 1, colorView, 65, 37, clearColor,
            depthView, 1.0f, true);
    NOVA_GL_CHECK(context, drawn.IsOk());
    if (drawn.IsErr()) {
        PrintDeviceError("GL04.Draw", drawn.GetError());
    }
    static u8 pixels[65 * 37 * 4];
    const Result<void> read = device.ReadTextureRGBA8TopLeft(color, 0, Span<u8>(pixels, sizeof(pixels)));
    NOVA_GL_CHECK(context, read.IsOk());
    if (read.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels, 0, 255, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 64, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 36 * 65, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 36 * 65 + 64, 255, 255, 0, 255, 0));
        PrintPixel("GL04_TL", pixels, 0);
        PrintPixel("GL04_TR", pixels, 64);
        PrintPixel("GL04_BL", pixels, 36 * 65);
        PrintPixel("GL04_BR", pixels, 36 * 65 + 64);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    WebGL2FramebufferDesc goodFb;
    goodFb.colorViews[0] = colorView;
    goodFb.colorCount = 1;
    goodFb.depthView = depthView;
    NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(goodFb).IsOk());

    TextureDesc depthSmallDesc = Texture2DDesc(32, 32, Format::D32Float, TextureUsage::DepthStencilAttachment);
    Result<TextureHandle> depthSmallResult = device.CreateTexture(depthSmallDesc);
    NOVA_GL_CHECK(context, depthSmallResult.IsOk());
    TextureViewHandle depthSmallView{};
    if (depthSmallResult.IsOk()) {
        Result<TextureViewHandle> view = device.CreateTextureView(depthSmallResult.Value(),
                                                                  DefaultViewDesc(TextureAspect::Depth));
        NOVA_GL_CHECK(context, view.IsOk());
        if (view.IsOk()) {
            depthSmallView = view.Value();
        }
    }
    WebGL2FramebufferDesc mismatched = goodFb;
    mismatched.depthView = depthSmallView;
    NOVA_GL_CHECK(context, mismatched.depthView.IsValid());
    NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(mismatched).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    WebGL2FramebufferDesc depthAsColor;
    depthAsColor.colorViews[0] = depthView;
    depthAsColor.colorCount = 1;
    NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(depthAsColor).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    WebGL2FramebufferDesc colorAsDepth;
    colorAsDepth.colorViews[0] = colorView;
    colorAsDepth.colorCount = 1;
    colorAsDepth.depthView = colorView;
    NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(colorAsDepth).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    WebGL2FramebufferDesc duplicate;
    duplicate.colorViews[0] = colorView;
    duplicate.colorViews[1] = colorView;
    duplicate.colorCount = 2;
    NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(duplicate).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    WebGL2FramebufferDesc emptyFb;
    NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(emptyFb).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // RHI encoder rejects mismatched extents before any GL call; no error leak.
    Result<CommandEncoder> encoderResult = MakeEncoder(device, allocator);
    NOVA_GL_CHECK(context, encoderResult.IsOk());
    if (encoderResult.IsOk()) {
        CommandEncoder encoder = static_cast<CommandEncoder&&>(encoderResult.Value());
        RenderPassColorAttachment colorAttachment;
        colorAttachment.view = colorView;
        colorAttachment.loadOp = LoadOp::Clear;
        colorAttachment.clearValue = clearColor;
        RenderPassDepthStencilAttachment depthAttachment;
        depthAttachment.view = depthSmallView;
        depthAttachment.depthLoadOp = LoadOp::Clear;
        depthAttachment.depthClearValue = 1.0f;
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&colorAttachment, 1);
        pass.depthStencil = &depthAttachment;
        NOVA_GL_CHECK(context, encoder.BeginRenderPass(pass).IsErr());
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
        encoder.Abort();
    }
}

void CaseGl05(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    Result<SamplerHandle> samplerResult = MakeNearestSampler(device);
    NOVA_GL_CHECK(context, samplerResult.IsOk());
    if (samplerResult.IsErr()) {
        return;
    }
    const SamplerHandle sampler = samplerResult.Value();
    u8 redPixels[16];
    u8 greenPixels[16];
    FillSolidRGBA(redPixels, 2, 2, 255, 0, 0, 255);
    FillSolidRGBA(greenPixels, 2, 2, 0, 255, 0, 255);
    TextureHandle redTexture{};
    TextureViewHandle redView{};
    TextureHandle greenTexture{};
    TextureViewHandle greenView{};
    NOVA_GL_CHECK(context, MakeSampledTexture(device, 2, 2, Format::RGBA8Unorm, redPixels, 0, redTexture, redView));
    NOVA_GL_CHECK(context, MakeSampledTexture(device, 2, 2, Format::RGBA8Unorm, greenPixels, 0, greenTexture,
                                             greenView));
    BindingLayoutEntry entries[4] = {
            {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {1, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {2, BindingType::Sampler, ShaderStage::Fragment, 1},
            {3, BindingType::Sampler, ShaderStage::Fragment, 1},
    };
    Result<BindGroupLayoutHandle> layoutResult = MakeLayout(device, 0, entries, 4);
    NOVA_GL_CHECK(context, layoutResult.IsOk());
    if (layoutResult.IsErr()) {
        PrintDeviceError("GL05.MakeLayout", layoutResult.GetError());
        return;
    }
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, &layoutResult.Value(), 1);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    BindGroupEntry groupEntries[4] = {
            {0, BindGroupResource::FromTextureView(redView)},
            {1, BindGroupResource::FromTextureView(greenView)},
            {2, BindGroupResource::FromSampler(sampler)},
            {3, BindGroupResource::FromSampler(sampler)},
    };
    Result<BindGroupHandle> groupResult = MakeBindGroup(device, layoutResult.Value(), groupEntries, 4);
    NOVA_GL_CHECK(context, groupResult.IsOk());
    if (groupResult.IsErr()) {
        PrintDeviceError("GL05.MakeBindGroup", groupResult.GetError());
        return;
    }
    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    if (quadResult.IsErr()) {
        return;
    }
    VertexBufferLayout bufferLayout{0, 16, false};
    VertexAttribute attributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> pipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kFullUVVS, kTwoTextureFS, &bufferLayout, 1, attributes, 2,
            &colorTarget, 1);
    NOVA_GL_CHECK(context, pipelineResult.IsOk());
    if (pipelineResult.IsErr()) {
        PrintDeviceError("GL05.Pipeline", pipelineResult.GetError());
        return;
    }
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, targetView));
    ColorF clear;
    clear.r = 0.0f;
    clear.g = 0.0f;
    clear.b = 1.0f;
    clear.a = 1.0f;
    const Result<void> drawn = DrawFullscreenAndSubmit(
            device, allocator, pipelineResult.Value(), groupResult.Value(), true, quadResult.Value(), 4, 1,
            targetView, 8, 8, clear);
    NOVA_GL_CHECK(context, drawn.IsOk());
    if (drawn.IsErr()) {
        PrintDeviceError("GL05.Draw", drawn.GetError());
    }
    static u8 pixels[8 * 8 * 4];
    const Result<void> read = device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
    NOVA_GL_CHECK(context, read.IsOk());
    if (read.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 255, 255, 0, 255, 1));
        PrintPixel("GL05_MULTITEX_CENTER", pixels, 4 * 8 + 4);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Exceed probed maxSampledTexturesPerShaderStage: explicit failure.
    const u32 sampledMax = device.GetLimits().maxSampledTexturesPerShaderStage;
    BindingLayoutEntry tooManyEntry{0, BindingType::SampledTexture, ShaderStage::Fragment, sampledMax + 1u};
    const size_t layoutsBefore = device.LiveBindGroupLayoutCount();
    Result<BindGroupLayoutHandle> tooMany = MakeLayout(device, 0, &tooManyEntry, 1);
    NOVA_GL_CHECK(context, tooMany.IsErr());
    NOVA_GL_CHECK(context, tooMany.Code() == ErrorCode::OutOfCapacity);
    NOVA_GL_CHECK(context, device.LiveBindGroupLayoutCount() == layoutsBefore);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    printf("GL05_LIMIT sampledMax=%u requested=%u errorCode=%u\n", static_cast<unsigned>(sampledMax),
           static_cast<unsigned>(sampledMax + 1u), static_cast<unsigned>(tooMany.Code()));
}

void CaseGl06(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    // Host std140 struct: mat4 M (64 bytes) + vec4 tint[2] (32 bytes) = 96 bytes.
    float uboData[24] = {
            2.0f, 0.0f, 0.0f, 0.0f,      // column 0 of row-major M
            1.0f, 3.0f, 0.0f, 0.0f,      // column 1
            0.0f, 0.0f, 0.5f, 0.0f,      // column 2
            3.0f, -2.0f, 0.25f, 1.0f,    // column 3
            9.0f, 9.0f, 9.0f, 9.0f,      // tint[0] distinct sentinel
            0.0f, 0.0f, 0.0f, 0.0f,      // tint[1] zero
    };
    BufferDesc uboDesc;
    uboDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    uboDesc.memory = MemoryType::Auto;
    uboDesc.size = sizeof(uboData);
    Result<BufferHandle> uboResult = device.CreateBuffer(uboDesc);
    NOVA_GL_CHECK(context, uboResult.IsOk());
    if (uboResult.IsErr()) {
        return;
    }
    const BufferHandle ubo = uboResult.Value();
    NOVA_GL_CHECK(context, device.WriteBuffer(ubo, 0,
                                              Span<const u8>(reinterpret_cast<const u8*>(uboData), sizeof(uboData)))
                                       .IsOk());
    BindingLayoutEntry layoutEntry{0, BindingType::UniformBuffer, ShaderStage::Vertex | ShaderStage::Fragment, 1};
    Result<BindGroupLayoutHandle> layoutResult = MakeLayout(device, 0, &layoutEntry, 1);
    NOVA_GL_CHECK(context, layoutResult.IsOk());
    if (layoutResult.IsErr()) {
        PrintDeviceError("GL06.MakeLayout", layoutResult.GetError());
        return;
    }
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, &layoutResult.Value(), 1);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    BindGroupEntry groupEntry{0, BindGroupResource::FromBuffer(ubo, 0, sizeof(uboData))};
    Result<BindGroupHandle> groupResult = MakeBindGroup(device, layoutResult.Value(), &groupEntry, 1);
    NOVA_GL_CHECK(context, groupResult.IsOk());
    if (groupResult.IsErr()) {
        PrintDeviceError("GL06.MakeBindGroup", groupResult.GetError());
        return;
    }
    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kFullPosQuad, 8);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    if (quadResult.IsErr()) {
        return;
    }
    VertexBufferLayout bufferLayout{0, 8, false};
    VertexAttribute attributes[1] = {{0, 0, VertexFormat::Float32x2, 0}};
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> pipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kFullPosVS, kUboFS, &bufferLayout, 1, attributes, 1, &colorTarget,
            1);
    NOVA_GL_CHECK(context, pipelineResult.IsOk());
    if (pipelineResult.IsErr()) {
        PrintDeviceError("GL06.Pipeline", pipelineResult.GetError());
        return;
    }
    const RenderPipelineHandle pipeline = pipelineResult.Value();
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, targetView));
    ColorF black;
    black.r = 0.0f;
    black.g = 0.0f;
    black.b = 0.0f;
    black.a = 1.0f;
    const Result<void> drawn = DrawFullscreenAndSubmit(
            device, allocator, pipeline, groupResult.Value(), true, quadResult.Value(), 4, 1, targetView, 8, 8,
            black);
    NOVA_GL_CHECK(context, drawn.IsOk());
    if (drawn.IsErr()) {
        PrintDeviceError("GL06.Draw", drawn.GetError());
    }
    static u8 pixels[8 * 8 * 4];
    const Result<void> read = device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
    NOVA_GL_CHECK(context, read.IsOk());
    if (read.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 223, 128, 128, 255, 2));
        PrintPixel("GL06_UBO_CENTER", pixels, 4 * 8 + 4);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    Result<WebGL2UniformBlockReport> reportResult = device.ReflectUniformBlock(pipeline, StringView("Frame"));
    NOVA_GL_CHECK(context, reportResult.IsOk());
    if (reportResult.IsOk()) {
        const WebGL2UniformBlockReport& report = reportResult.Value();
        printf("GL06_BLOCK dataSize=%u fields=%u binding=%u\n", static_cast<unsigned>(report.dataSize),
               static_cast<unsigned>(report.fieldCount), static_cast<unsigned>(report.blockBinding));
        NOVA_GL_CHECK(context, report.dataSize == 96u);
        NOVA_GL_CHECK(context, report.fieldCount == 2u);
        bool foundM = false;
        bool foundTint = false;
        for (u32 i = 0; i < report.fieldCount; ++i) {
            const WebGL2UniformBlockField& field = report.fields[i];
            printf("GL06_FIELD %s offset=%u size=%u arrayStride=%u matrixStride=%u rowMajor=%d\n", field.name,
                   static_cast<unsigned>(field.offset), static_cast<unsigned>(field.size),
                   static_cast<unsigned>(field.arrayStride), static_cast<unsigned>(field.matrixStride),
                   field.rowMajor ? 1 : 0);
            if (strcmp(field.name, "M") == 0) {
                foundM = true;
                NOVA_GL_CHECK(context, field.offset == 0u && field.size == 64u);
            } else if (strcmp(field.name, "tint") == 0) {
                foundTint = true;
                NOVA_GL_CHECK(context, field.offset == 64u && field.size == 32u && field.arrayStride == 16u);
            }
        }
        NOVA_GL_CHECK(context, foundM && foundTint);
    } else {
        PrintDeviceError("GL06.Reflect", reportResult.GetError());
    }
    NOVA_GL_CHECK(context, device.ReflectUniformBlock(pipeline, StringView("MissingBlock")).IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    WebGL2UniformFieldDesc expected[2] = {
            {StringView("M"), 0, 64},
            {StringView("tint"), 64, 32},
    };
    NOVA_GL_CHECK(context,
                  device.ValidateUniformBlockLayout(pipeline, StringView("Frame"), Span<const WebGL2UniformFieldDesc>(
                                                                                      expected, 2),
                                                    96, 0)
                          .IsOk());
    WebGL2UniformFieldDesc badOffset[2] = {
            {StringView("M"), 4, 64},
            {StringView("tint"), 64, 32},
    };
    Result<void> offsetResult = device.ValidateUniformBlockLayout(
            pipeline, StringView("Frame"), Span<const WebGL2UniformFieldDesc>(badOffset, 2), 96, 0);
    NOVA_GL_CHECK(context, offsetResult.IsErr() && offsetResult.Code() == ErrorCode::InvalidAlignment);
    Result<void> sizeResult = device.ValidateUniformBlockLayout(
            pipeline, StringView("Frame"), Span<const WebGL2UniformFieldDesc>(expected, 2), 80, 0);
    NOVA_GL_CHECK(context, sizeResult.IsErr() && sizeResult.Code() == ErrorCode::InvalidArgument);
    Result<void> missingField = device.ValidateUniformBlockLayout(
            pipeline, StringView("Frame"), Span<const WebGL2UniformFieldDesc>(expected, 1), 96, 0);
    NOVA_GL_CHECK(context, missingField.IsErr());
    WebGL2UniformFieldDesc unknownField[2] = {
            {StringView("M"), 0, 64},
            {StringView("Nope"), 64, 32},
    };
    Result<void> unknownResult = device.ValidateUniformBlockLayout(
            pipeline, StringView("Frame"), Span<const WebGL2UniformFieldDesc>(unknownField, 2), 96, 0);
    NOVA_GL_CHECK(context, unknownResult.IsErr() && unknownResult.Code() == ErrorCode::NotFound);
    const u32 alignment = static_cast<u32>(device.GetContextInfo().uniformBufferOffsetAlignment);
    Result<void> misaligned = device.ValidateUniformBlockLayout(
            pipeline, StringView("Frame"), Span<const WebGL2UniformFieldDesc>(expected, 2), 96, alignment + 1u);
    NOVA_GL_CHECK(context, misaligned.IsErr() && misaligned.Code() == ErrorCode::InvalidAlignment);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    BindGroupEntry misalignedEntry{0, BindGroupResource::FromBuffer(ubo, 1, sizeof(uboData))};
    Result<BindGroupHandle> misalignedGroup = MakeBindGroup(device, layoutResult.Value(), &misalignedEntry, 1);
    NOVA_GL_CHECK(context, misalignedGroup.IsErr());
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    BindGroupEntry smallEntry{0, BindGroupResource::FromBuffer(ubo, 0, 64)};
    Result<BindGroupHandle> smallGroupResult = MakeBindGroup(device, layoutResult.Value(), &smallEntry, 1);
    NOVA_GL_CHECK(context, smallGroupResult.IsOk());
    if (smallGroupResult.IsOk()) {
        const u64 tokenBefore = device.LastSubmittedToken().value;
        const Result<void> smallDraw = DrawFullscreenAndSubmit(
                device, allocator, pipeline, smallGroupResult.Value(), true, quadResult.Value(), 4, 1, targetView, 8,
                8, black);
        NOVA_GL_CHECK(context, smallDraw.IsErr());
        NOVA_GL_CHECK(context, device.LastSubmittedToken().value == tokenBefore);
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }
}

void CaseGl07(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    Result<BufferHandle> quadResult = MakeFloatBuffer(device, kFullPosQuad, 8);
    NOVA_GL_CHECK(context, quadResult.IsOk());
    if (quadResult.IsErr()) {
        return;
    }
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    VertexBufferLayout bufferLayout{0, 8, false};
    VertexAttribute attributes[1] = {{0, 0, VertexFormat::Float32x2, 0}};
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> redPipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kFullPosVS, kRedFS, &bufferLayout, 1, attributes, 1,
            &colorTarget, 1);
    NOVA_GL_CHECK(context, redPipelineResult.IsOk());
    if (redPipelineResult.IsErr()) {
        PrintDeviceError("GL07.RedPipeline", redPipelineResult.GetError());
        return;
    }
    const RenderPipelineHandle pipeline = redPipelineResult.Value();
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, targetView));
    ColorF black;
    black.r = 0.0f;
    black.g = 0.0f;
    black.b = 0.0f;
    black.a = 1.0f;
    static u8 pixels[8 * 8 * 4];
    auto renderAndRead = [&](const char* label) -> bool {
        const Result<void> drawn = DrawFullscreenAndSubmit(
                device, allocator, pipeline, BindGroupHandle{}, false, quadResult.Value(), 4, 1, targetView, 8, 8,
                black);
        NOVA_GL_CHECK(context, drawn.IsOk());
        if (drawn.IsErr()) {
            printf("GL07_DRAW_FAIL %s code=%u\n", label, static_cast<unsigned>(drawn.Code()));
            PrintDeviceError(label, drawn.GetError());
            return false;
        }
        const Result<void> read = device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
        NOVA_GL_CHECK(context, read.IsOk());
        return read.IsOk();
    };
    NOVA_GL_CHECK(context, renderAndRead("initial_red"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 255, 0, 0, 255, 1));
    PrintPixel("GL07_INITIAL", pixels, 4 * 8 + 4);

    // Compile failure: source-line diagnostic, no leak, old program untouched.
    const size_t shadersBeforeCompile = device.LiveShaderCount();
    ShaderModuleDesc badShaderDesc = MakeShaderDesc(ShaderStage::Vertex, StringView(kBadSyntaxVS));
    Result<ShaderModuleHandle> badShader = device.CreateShaderModule(badShaderDesc);
    NOVA_GL_CHECK(context, badShader.IsErr());
    NOVA_GL_CHECK(context, badShader.Code() == ErrorCode::CompileFailed);
    NOVA_GL_CHECK(context, device.LiveShaderCount() == shadersBeforeCompile);
    StringView compileDiagnostic = device.LastDiagnostic();
    printf("GL07_COMPILE_DIAG %s\n", compileDiagnostic.Data() == nullptr ? "" : compileDiagnostic.Data());
    NOVA_GL_CHECK(context, ContainsText(compileDiagnostic, "source line"));
    NOVA_GL_CHECK(context, ContainsText(compileDiagnostic, "missingSymbol"));
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    NOVA_GL_CHECK(context, renderAndRead("after_compile_failure"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 255, 0, 0, 255, 1));

    // Link failure: both shaders compile, link fails, pipeline count unchanged.
    ShaderModuleDesc linkVsDesc = MakeShaderDesc(ShaderStage::Vertex, StringView(kLinkBadVS));
    ShaderModuleDesc linkFsDesc = MakeShaderDesc(ShaderStage::Fragment, StringView(kLinkBadFS));
    Result<ShaderModuleHandle> linkVs = device.CreateShaderModule(linkVsDesc);
    Result<ShaderModuleHandle> linkFs = device.CreateShaderModule(linkFsDesc);
    NOVA_GL_CHECK(context, linkVs.IsOk() && linkFs.IsOk());
    if (linkVs.IsOk() && linkFs.IsOk()) {
        const size_t pipelinesBefore = device.LiveRenderPipelineCount();
        RenderPipelineDesc badPipelineDesc;
        badPipelineDesc.label = StringView("bad_link_pipeline");
        badPipelineDesc.layout = pipelineLayoutResult.Value();
        badPipelineDesc.vertexShader = linkVs.Value();
        badPipelineDesc.fragmentShader = linkFs.Value();
        badPipelineDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&bufferLayout, 1);
        badPipelineDesc.vertexLayout.attributes = Span<const VertexAttribute>(attributes, 1);
        badPipelineDesc.primitive.topology = PrimitiveTopology::TriangleStrip;
        badPipelineDesc.primitive.cullMode = CullMode::None;
        badPipelineDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1);
        badPipelineDesc.sampleCount = 1;
        Result<RenderPipelineHandle> badPipeline = device.CreateRenderPipeline(badPipelineDesc);
        NOVA_GL_CHECK(context, badPipeline.IsErr());
        NOVA_GL_CHECK(context, badPipeline.Code() == ErrorCode::CompileFailed);
        NOVA_GL_CHECK(context, device.LiveRenderPipelineCount() == pipelinesBefore);
        StringView linkDiagnostic = device.LastDiagnostic();
        printf("GL07_LINK_DIAG %s\n", linkDiagnostic.Data() == nullptr ? "" : linkDiagnostic.Data());
        NOVA_GL_CHECK(context, ContainsText(linkDiagnostic, "link"));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }
    NOVA_GL_CHECK(context, renderAndRead("after_link_failure"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 255, 0, 0, 255, 1));

    // Valid recompile to blue, then failed recompile/link preserves blue.
    Result<void> recompileBlue =
            device.RecompilePipeline(pipeline, StringView(kFullPosVS), StringView(kBlueFS));
    NOVA_GL_CHECK(context, recompileBlue.IsOk());
    if (recompileBlue.IsErr()) {
        PrintDeviceError("GL07.RecompileBlue", recompileBlue.GetError());
    }
    NOVA_GL_CHECK(context, renderAndRead("after_recompile_blue"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 0, 0, 255, 255, 1));
    PrintPixel("GL07_RECOMPILED_BLUE", pixels, 4 * 8 + 4);

    Result<void> badRecompile =
            device.RecompilePipeline(pipeline, StringView(kFullPosVS), StringView(kBadSyntaxVS));
    NOVA_GL_CHECK(context, badRecompile.IsErr());
    NOVA_GL_CHECK(context, badRecompile.Code() == ErrorCode::CompileFailed);
    NOVA_GL_CHECK(context, ContainsText(device.LastDiagnostic(), "source line"));
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    NOVA_GL_CHECK(context, renderAndRead("after_failed_recompile"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 0, 0, 255, 255, 1));

    Result<void> badLinkRecompile =
            device.RecompilePipeline(pipeline, StringView(kLinkBadVS), StringView(kLinkBadFS));
    NOVA_GL_CHECK(context, badLinkRecompile.IsErr());
    NOVA_GL_CHECK(context, badLinkRecompile.Code() == ErrorCode::CompileFailed);
    NOVA_GL_CHECK(context, ContainsText(device.LastDiagnostic(), "link"));
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
    NOVA_GL_CHECK(context, renderAndRead("after_failed_link_recompile"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 0, 0, 255, 255, 1));

    Result<void> recompileGreen =
            device.RecompilePipeline(pipeline, StringView(kFullPosVS), StringView(kGreenFS));
    NOVA_GL_CHECK(context, recompileGreen.IsOk());
    NOVA_GL_CHECK(context, renderAndRead("after_recompile_green"));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 8 + 4, 0, 255, 0, 255, 1));
    PrintPixel("GL07_RECOMPILED_GREEN", pixels, 4 * 8 + 4);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl08(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    Result<BufferHandle> posResult = MakeFloatBuffer(device, kFullPosQuad, 8);
    const float offsets[4] = {-0.5f, 0.0f, 0.5f, 0.0f};
    Result<BufferHandle> offsetResult = MakeFloatBuffer(device, offsets, 4);
    NOVA_GL_CHECK(context, posResult.IsOk() && offsetResult.IsOk());
    if (posResult.IsErr() || offsetResult.IsErr()) {
        return;
    }
    Result<PipelineLayoutHandle> pipelineLayoutResult = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pipelineLayoutResult.IsOk());
    if (pipelineLayoutResult.IsErr()) {
        return;
    }
    VertexBufferLayout instancedBuffers[2] = {{0, 8, false}, {1, 8, true}};
    VertexAttribute instancedAttributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 1, VertexFormat::Float32x2, 0},
    };
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> instancedPipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kInstancedVS, kInstancedFS, instancedBuffers, 2,
            instancedAttributes, 2, &colorTarget, 1);
    NOVA_GL_CHECK(context, instancedPipelineResult.IsOk());
    if (instancedPipelineResult.IsErr()) {
        PrintDeviceError("GL08.InstancedPipeline", instancedPipelineResult.GetError());
        return;
    }
    TextureHandle target{};
    TextureViewHandle targetView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 64, 64, target, targetView));
    ColorF black;
    black.r = 0.0f;
    black.g = 0.0f;
    black.b = 0.0f;
    black.a = 1.0f;
    Result<CommandEncoder> encoderResult = BeginColorPass(device, allocator, targetView, 64, 64, black);
    NOVA_GL_CHECK(context, encoderResult.IsOk());
    if (encoderResult.IsErr()) {
        return;
    }
    {
        CommandEncoder encoder = static_cast<CommandEncoder&&>(encoderResult.Value());
        ViewportRect viewport{0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f};
        Rect2D scissor{0, 0, 64, 64};
        Result<void> step = encoder.SetPipeline(instancedPipelineResult.Value());
        if (step.IsOk()) step = encoder.SetVertexBuffer(0, posResult.Value(), 0);
        if (step.IsOk()) step = encoder.SetVertexBuffer(1, offsetResult.Value(), 0);
        if (step.IsOk()) step = encoder.SetViewport(viewport);
        if (step.IsOk()) step = encoder.SetScissor(scissor);
        if (step.IsOk()) step = encoder.Draw(4, 2, 0, 0);
        if (step.IsOk()) step = encoder.EndRenderPass();
        NOVA_GL_CHECK(context, step.IsOk());
        if (step.IsErr()) {
            PrintDeviceError("GL08.InstancedEncode", step.GetError());
        }
        const Result<void> submitted = step.IsOk() ? FinishAndSubmit(device, encoder) : step;
        NOVA_GL_CHECK(context, submitted.IsOk());
        if (submitted.IsErr()) {
            PrintDeviceError("GL08.InstancedSubmit", submitted.GetError());
        }
    }
    static u8 pixels[64 * 64 * 4];
    Result<void> read = device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels)));
    NOVA_GL_CHECK(context, read.IsOk());
    if (read.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels, 32 * 64 + 16, 0, 128, 128, 255, 1));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 32 * 64 + 48, 255, 128, 128, 255, 1));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 2 * 64 + 32, 0, 0, 0, 255, 0));
        PrintPixel("GL08_INSTANCED_LEFT", pixels, 32 * 64 + 16);
        PrintPixel("GL08_INSTANCED_RIGHT", pixels, 32 * 64 + 48);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Switch back to a non-instanced draw sharing attribute location 1: stale
    // divisor 1 from the instanced draw must be explicitly reset to 0.
    Result<BufferHandle> cornerResult = MakeFloatBuffer(device, kCornerColorQuad, 24);
    NOVA_GL_CHECK(context, cornerResult.IsOk());
    if (cornerResult.IsErr()) {
        return;
    }
    VertexBufferLayout vertexBuffers[1] = {{0, 24, false}};
    VertexAttribute vertexAttributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x4, 8},
    };
    Result<RenderPipelineHandle> nonInstancedPipelineResult = MakePipeline(
            device, pipelineLayoutResult.Value(), kSolidVS, kSolidFS, vertexBuffers, 1, vertexAttributes, 2,
            &colorTarget, 1);
    NOVA_GL_CHECK(context, nonInstancedPipelineResult.IsOk());
    if (nonInstancedPipelineResult.IsErr()) {
        PrintDeviceError("GL08.NonInstancedPipeline", nonInstancedPipelineResult.GetError());
        return;
    }
    TextureHandle target2{};
    TextureViewHandle targetView2{};
    NOVA_GL_CHECK(context, MakeTarget(device, 64, 64, target2, targetView2));
    const Result<void> nonInstancedDraw = DrawFullscreenAndSubmit(
            device, allocator, nonInstancedPipelineResult.Value(), BindGroupHandle{}, false, cornerResult.Value(), 4,
            1, targetView2, 64, 64, black);
    NOVA_GL_CHECK(context, nonInstancedDraw.IsOk());
    if (nonInstancedDraw.IsErr()) {
        PrintDeviceError("GL08.NonInstancedDraw", nonInstancedDraw.GetError());
    }
    read = device.ReadTextureRGBA8TopLeft(target2, 0, Span<u8>(pixels, sizeof(pixels)));
    NOVA_GL_CHECK(context, read.IsOk());
    if (read.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels, 0, 255, 0, 0, 255, 25));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 63, 0, 255, 0, 255, 25));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 63 * 64, 0, 0, 255, 255, 25));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 63 * 64 + 63, 255, 255, 0, 255, 25));
        PrintPixel("GL08_NONINST_TL", pixels, 0);
        PrintPixel("GL08_NONINST_TR", pixels, 63);
        PrintPixel("GL08_NONINST_BL", pixels, 63 * 64);
        PrintPixel("GL08_NONINST_BR", pixels, 63 * 64 + 63);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl09(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    ColorF black{0.0f, 0.0f, 0.0f, 1.0f};
    Result<PipelineLayoutHandle> emptyLayout = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, emptyLayout.IsOk());
    if (emptyLayout.IsErr()) {
        return;
    }
    Result<BufferHandle> cornerQuadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, cornerQuadResult.IsOk());
    if (cornerQuadResult.IsErr()) {
        return;
    }
    VertexBufferLayout solidBufferLayout{0, 16, false};
    VertexAttribute solidAttributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> solidPipelineResult = MakePipeline(
            device, emptyLayout.Value(), kFullUVVS, kQuadrantFS, &solidBufferLayout, 1, solidAttributes, 2,
            &colorTarget, 1);
    NOVA_GL_CHECK(context, solidPipelineResult.IsOk());
    if (solidPipelineResult.IsErr()) {
        PrintDeviceError("GL09.SolidPipeline", solidPipelineResult.GetError());
        return;
    }

    // Pass 1: render 4-corner scene into offscreen texture 1.
    TextureHandle tex1{};
    TextureViewHandle view1{};
    TextureHandle tex2{};
    TextureViewHandle view2{};
    NOVA_GL_CHECK(context, MakeTarget(device, 65, 37, tex1, view1));
    NOVA_GL_CHECK(context, MakeTarget(device, 65, 37, tex2, view2));
    const Result<void> pass1 = DrawFullscreenAndSubmit(
            device, allocator, solidPipelineResult.Value(), BindGroupHandle{}, false, cornerQuadResult.Value(), 4, 1,
            view1, 65, 37, black);
    NOVA_GL_CHECK(context, pass1.IsOk());
    if (pass1.IsErr()) {
        PrintDeviceError("GL09.Pass1", pass1.GetError());
    }
    static u8 pixels1[65 * 37 * 4];
    static u8 pixels2[65 * 37 * 4];
    Result<void> read1 = device.ReadTextureRGBA8TopLeft(tex1, 0, Span<u8>(pixels1, sizeof(pixels1)));
    NOVA_GL_CHECK(context, read1.IsOk());
    if (read1.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels1, 0, 255, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels1, 64, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels1, 36 * 65, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels1, 36 * 65 + 64, 255, 255, 0, 255, 0));
    }

    // Pass 2: resample texture 1 into texture 2 with standard UVs.
    Result<SamplerHandle> samplerResult = MakeNearestSampler(device);
    NOVA_GL_CHECK(context, samplerResult.IsOk());
    if (samplerResult.IsErr()) {
        return;
    }
    BindingLayoutEntry textureLayoutEntries[2] = {
            {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {1, BindingType::Sampler, ShaderStage::Fragment, 1},
    };
    Result<BindGroupLayoutHandle> textureLayoutResult = MakeLayout(device, 0, textureLayoutEntries, 2);
    NOVA_GL_CHECK(context, textureLayoutResult.IsOk());
    if (textureLayoutResult.IsErr()) {
        return;
    }
    Result<PipelineLayoutHandle> texturePipelineLayout =
            MakePipelineLayout(device, &textureLayoutResult.Value(), 1);
    NOVA_GL_CHECK(context, texturePipelineLayout.IsOk());
    if (texturePipelineLayout.IsErr()) {
        return;
    }
    BindGroupEntry textureGroupEntries[2] = {
            {0, BindGroupResource::FromTextureView(view1)},
            {1, BindGroupResource::FromSampler(samplerResult.Value())},
    };
    Result<BindGroupHandle> textureGroup =
            MakeBindGroup(device, textureLayoutResult.Value(), textureGroupEntries, 2);
    NOVA_GL_CHECK(context, textureGroup.IsOk());
    if (textureGroup.IsErr()) {
        return;
    }
    Result<BufferHandle> uvQuadResult = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, uvQuadResult.IsOk());
    VertexBufferLayout uvBufferLayout{0, 16, false};
    VertexAttribute uvAttributes[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    Result<RenderPipelineHandle> texturePipelineResult = MakePipeline(
            device, texturePipelineLayout.Value(), kFullUVVS, kTexturedColorFS, &uvBufferLayout, 1, uvAttributes, 2,
            &colorTarget, 1);
    NOVA_GL_CHECK(context, texturePipelineResult.IsOk());
    if (texturePipelineResult.IsErr() || uvQuadResult.IsErr()) {
        return;
    }
    const Result<void> pass2 = DrawFullscreenAndSubmit(
            device, allocator, texturePipelineResult.Value(), textureGroup.Value(), true, uvQuadResult.Value(), 4, 1,
            view2, 65, 37, black);
    NOVA_GL_CHECK(context, pass2.IsOk());
    if (pass2.IsErr()) {
        PrintDeviceError("GL09.Pass2", pass2.GetError());
    }
    Result<void> read2 = device.ReadTextureRGBA8TopLeft(tex2, 0, Span<u8>(pixels2, sizeof(pixels2)));
    NOVA_GL_CHECK(context, read2.IsOk());
    if (read2.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(pixels2, 0, 255, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels2, 64, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels2, 36 * 65, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels2, 36 * 65 + 64, 255, 255, 0, 255, 0));
        PrintPixel("GL09_RESAMPLE_TL", pixels2, 0);
        PrintPixel("GL09_RESAMPLE_TR", pixels2, 64);
        PrintPixel("GL09_RESAMPLE_BL", pixels2, 36 * 65);
        PrintPixel("GL09_RESAMPLE_BR", pixels2, 36 * 65 + 64);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Viewport/scissor top-left translation: scissor (7,3,11,5) on 65x37 -> 55 pixels.
    Result<BufferHandle> fullPosResult = MakeFloatBuffer(device, kFullPosQuad, 8);
    NOVA_GL_CHECK(context, fullPosResult.IsOk());
    if (fullPosResult.IsErr()) {
        return;
    }
    VertexBufferLayout posLayout{0, 8, false};
    VertexAttribute posAttr[1] = {{0, 0, VertexFormat::Float32x2, 0}};
    Result<RenderPipelineHandle> whitePipelineResult = MakePipeline(
            device, emptyLayout.Value(), kFullPosVS, kWhiteFS, &posLayout, 1, posAttr, 1, &colorTarget, 1);
    NOVA_GL_CHECK(context, whitePipelineResult.IsOk());
    if (whitePipelineResult.IsErr()) {
        return;
    }
    TextureHandle tex3{};
    TextureViewHandle view3{};
    NOVA_GL_CHECK(context, MakeTarget(device, 65, 37, tex3, view3));
    Rect2D scissorRect{7, 3, 11, 5};
    const Result<void> scissorDraw = DrawFullscreenAndSubmit(
            device, allocator, whitePipelineResult.Value(), BindGroupHandle{}, false, fullPosResult.Value(), 4, 1,
            view3, 65, 37, black, TextureViewHandle{}, 1.0f, false, &scissorRect);
    NOVA_GL_CHECK(context, scissorDraw.IsOk());
    if (scissorDraw.IsErr()) {
        PrintDeviceError("GL09.ScissorDraw", scissorDraw.GetError());
    }
    static u8 pixels3[65 * 37 * 4];
    Result<void> read3 = device.ReadTextureRGBA8TopLeft(tex3, 0, Span<u8>(pixels3, sizeof(pixels3)));
    NOVA_GL_CHECK(context, read3.IsOk());
    if (read3.IsOk()) {
        u32 whiteCount = 0;
        bool outsideWhite = false;
        for (u32 y = 0; y < 37u; ++y) {
            for (u32 x = 0; x < 65u; ++x) {
                const u8* p = pixels3 + (y * 65u + x) * 4u;
                const bool white = p[0] > 200u && p[1] > 200u && p[2] > 200u;
                if (white) {
                    ++whiteCount;
                    if (x < 7u || x >= 18u || y < 3u || y >= 8u) {
                        outsideWhite = true;
                    }
                }
            }
        }
        printf("GL09_SCISSOR white_pixels=%u outside=%d\n", static_cast<unsigned>(whiteCount),
               outsideWhite ? 1 : 0);
        NOVA_GL_CHECK(context, whiteCount == 55u && !outsideWhite);
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 3 * 65 + 7, 255, 255, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 7 * 65 + 17, 255, 255, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 3 * 65 + 6, 0, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 3 * 65 + 18, 0, 0, 0, 255, 0));
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Viewport top-left translation: viewport (10,5,20,10) -> 200 pixels.
    TextureHandle tex4{};
    TextureViewHandle view4{};
    NOVA_GL_CHECK(context, MakeTarget(device, 65, 37, tex4, view4));
    Result<CommandEncoder> viewportEncoder = BeginColorPass(device, allocator, view4, 65, 37, black);
    NOVA_GL_CHECK(context, viewportEncoder.IsOk());
    if (viewportEncoder.IsOk()) {
        CommandEncoder encoder = static_cast<CommandEncoder&&>(viewportEncoder.Value());
        ViewportRect viewport{10.0f, 5.0f, 20.0f, 10.0f, 0.0f, 1.0f};
        Rect2D fullScissor{0, 0, 65, 37};
        Result<void> step = encoder.SetPipeline(whitePipelineResult.Value());
        if (step.IsOk()) step = encoder.SetVertexBuffer(0, fullPosResult.Value(), 0);
        if (step.IsOk()) step = encoder.SetViewport(viewport);
        if (step.IsOk()) step = encoder.SetScissor(fullScissor);
        if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
        if (step.IsOk()) step = encoder.EndRenderPass();
        NOVA_GL_CHECK(context, step.IsOk());
        const Result<void> submitted = step.IsOk() ? FinishAndSubmit(device, encoder) : step;
        NOVA_GL_CHECK(context, submitted.IsOk());
    }
    Result<void> read4 = device.ReadTextureRGBA8TopLeft(tex4, 0, Span<u8>(pixels3, sizeof(pixels3)));
    NOVA_GL_CHECK(context, read4.IsOk());
    if (read4.IsOk()) {
        u32 whiteCount = 0;
        bool outsideWhite = false;
        for (u32 y = 0; y < 37u; ++y) {
            for (u32 x = 0; x < 65u; ++x) {
                const u8* p = pixels3 + (y * 65u + x) * 4u;
                const bool white = p[0] > 200u && p[1] > 200u && p[2] > 200u;
                if (white) {
                    ++whiteCount;
                    if (x < 10u || x >= 30u || y < 5u || y >= 15u) {
                        outsideWhite = true;
                    }
                }
            }
        }
        printf("GL09_VIEWPORT white_pixels=%u outside=%d\n", static_cast<unsigned>(whiteCount),
               outsideWhite ? 1 : 0);
        NOVA_GL_CHECK(context, whiteCount == 200u && !outsideWhite);
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 5 * 65 + 10, 255, 255, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 14 * 65 + 29, 255, 255, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels3, 5 * 65 + 9, 0, 0, 0, 255, 0));
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Depth mapping with [0,1] RHI depth converted once in the shader.
    TextureHandle depthColor{};
    TextureViewHandle depthColorView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 32, 32, depthColor, depthColorView));
    Result<TextureHandle> depthResult =
            device.CreateTexture(Texture2DDesc(32, 32, Format::D32Float, TextureUsage::DepthStencilAttachment));
    NOVA_GL_CHECK(context, depthResult.IsOk());
    if (depthResult.IsErr()) {
        return;
    }
    Result<TextureViewHandle> depthViewResult =
            device.CreateTextureView(depthResult.Value(), DefaultViewDesc(TextureAspect::Depth));
    NOVA_GL_CHECK(context, depthViewResult.IsOk());
    if (depthViewResult.IsErr()) {
        return;
    }
    VertexBufferLayout depthBufferLayout{0, 28, false};
    VertexAttribute depthAttributes[3] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x4, 8},
            {2, 0, VertexFormat::Float32, 24},
    };
    Result<RenderPipelineHandle> depthPipelineResult = MakePipeline(
            device, emptyLayout.Value(), kColorZVS, kSolidFS, &depthBufferLayout, 1, depthAttributes, 3,
            &colorTarget, 1, Format::D32Float, CompareOp::Less, true);
    NOVA_GL_CHECK(context, depthPipelineResult.IsOk());
    if (depthPipelineResult.IsErr()) {
        PrintDeviceError("GL09.DepthPipeline", depthPipelineResult.GetError());
        return;
    }
    float farQuad[28] = {
            -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.75f,
             1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.75f,
            -1.0f,  1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.75f,
             1.0f,  1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.75f,
    };
    float nearQuad[28] = {
            -1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.25f,
             1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.25f,
            -1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.25f,
             1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.25f,
    };
    Result<BufferHandle> farResult = MakeFloatBuffer(device, farQuad, 28);
    Result<BufferHandle> nearResult = MakeFloatBuffer(device, nearQuad, 28);
    NOVA_GL_CHECK(context, farResult.IsOk() && nearResult.IsOk());
    if (farResult.IsErr() || nearResult.IsErr()) {
        return;
    }
    static u8 depthPixels[32 * 32 * 4];
    auto drawDepthPass = [&](float depthClear, bool drawFar, bool drawNear, const char* label) {
        Result<CommandEncoder> encResult =
                BeginColorPass(device, allocator, depthColorView, 32, 32, black, depthViewResult.Value(), depthClear,
                               true);
        NOVA_GL_CHECK(context, encResult.IsOk());
        if (encResult.IsErr()) {
            return;
        }
        CommandEncoder encoder = static_cast<CommandEncoder&&>(encResult.Value());
        ViewportRect viewport{0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f};
        Rect2D scissor{0, 0, 32, 32};
        Result<void> step = encoder.SetPipeline(depthPipelineResult.Value());
        if (step.IsOk()) step = encoder.SetViewport(viewport);
        if (step.IsOk()) step = encoder.SetScissor(scissor);
        if (step.IsOk() && drawFar) {
            step = encoder.SetVertexBuffer(0, farResult.Value(), 0);
            if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
        }
        if (step.IsOk() && drawNear) {
            step = encoder.SetVertexBuffer(0, nearResult.Value(), 0);
            if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
        }
        if (step.IsOk()) step = encoder.EndRenderPass();
        NOVA_GL_CHECK(context, step.IsOk());
        if (step.IsErr()) {
            PrintDeviceError(label, step.GetError());
            return;
        }
        const Result<void> submitted = FinishAndSubmit(device, encoder);
        NOVA_GL_CHECK(context, submitted.IsOk());
        if (submitted.IsErr()) {
            PrintDeviceError(label, submitted.GetError());
        }
    };
    drawDepthPass(1.0f, true, true, "GL09.DepthPass1");
    Result<void> depthRead = device.ReadTextureRGBA8TopLeft(depthColor, 0, Span<u8>(depthPixels, sizeof(depthPixels)));
    NOVA_GL_CHECK(context, depthRead.IsOk());
    if (depthRead.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(depthPixels, 16 * 32 + 16, 255, 0, 0, 255, 1));
        PrintPixel("GL09_DEPTH_NEAR_WINS", depthPixels, 16 * 32 + 16);
    }
    drawDepthPass(0.375f, true, false, "GL09.DepthPass2");
    depthRead = device.ReadTextureRGBA8TopLeft(depthColor, 0, Span<u8>(depthPixels, sizeof(depthPixels)));
    NOVA_GL_CHECK(context, depthRead.IsOk());
    if (depthRead.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(depthPixels, 16 * 32 + 16, 0, 0, 0, 255, 1));
    }
    drawDepthPass(0.375f, false, true, "GL09.DepthPass3");
    depthRead = device.ReadTextureRGBA8TopLeft(depthColor, 0, Span<u8>(depthPixels, sizeof(depthPixels)));
    NOVA_GL_CHECK(context, depthRead.IsOk());
    if (depthRead.IsOk()) {
        NOVA_GL_CHECK(context, PixelMatches(depthPixels, 16 * 32 + 16, 255, 0, 0, 255, 1));
        PrintPixel("GL09_DEPTH_AFTER_CLEAR_0375", depthPixels, 16 * 32 + 16);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

// ---------------------------------------------------------------------------
// G04 / WP-03 WebGL2 Backend Upgrade Regression Cases (GL-12 .. GL-18)
// ---------------------------------------------------------------------------

void CaseGl12(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // 1. WriteBuffer skips CPU UploadRing copy (even for large writes and Index buffers!).
    const size_t ringUsedBefore = device.GetUploadRing().UsedBytes();
    BufferDesc bigDesc;
    bigDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    bigDesc.memory = MemoryType::Auto;
    bigDesc.size = 80u * 1024u;
    Result<BufferHandle> bigBuf = device.CreateBuffer(bigDesc);
    NOVA_GL_CHECK(context, bigBuf.IsOk());
    static u8 bigPayload[80u * 1024u];
    memset(bigPayload, 0x5Au, sizeof(bigPayload));
    if (bigBuf.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(bigBuf.Value(), 0,
                                                  Span<const u8>(bigPayload, sizeof(bigPayload))).IsOk());
        NOVA_GL_CHECK(context, device.GetUploadRing().UsedBytes() == ringUsedBefore);
    }
    // Index buffer WriteBuffer must use GL_ELEMENT_ARRAY_BUFFER (zero GL_INVALID_OPERATION).
    BufferDesc idxDesc;
    idxDesc.usage = BufferUsage::Index | BufferUsage::CopyDst | BufferUsage::CopySrc;
    idxDesc.memory = MemoryType::Auto;
    idxDesc.size = 16;
    Result<BufferHandle> idxBuf = device.CreateBuffer(idxDesc);
    NOVA_GL_CHECK(context, idxBuf.IsOk());
    const u16 indices[6] = {0, 1, 2, 2, 1, 3};
    if (idxBuf.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(idxBuf.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(indices), sizeof(indices))).IsOk());
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 2. Pure PBO sub-region CopyBufferToTexture (zero glGetBufferSubData readbacks) + alternating CPU upload.
    TextureHandle tex{};
    TextureViewHandle view{};
    static u8 basePixels[16 * 12 * 4];
    FillSolidRGBA(basePixels, 16, 12, 10, 20, 30, 255);
    NOVA_GL_CHECK(context, MakeSampledTexture(device, 16, 12, Format::RGBA8Unorm, basePixels, 0, tex, view));

    // Staging buffer holding:
    //  - offset 0: 5x3 dirty rect with bytesPerRow=28 (7 pixels stride, 5 active pixels, odd width 5!)
    //  - offset 128: 3x2 dirty rect with bytesPerRow=14 (non-pixel-aligned byte stride for RGBA8!)
    static u8 stagingData[256];
    memset(stagingData, 0xEE, sizeof(stagingData));
    for (u32 y = 0; y < 3u; ++y) {
        for (u32 x = 0; x < 5u; ++x) {
            u8* p = stagingData + y * 28u + x * 4u;
            p[0] = static_cast<u8>(100u + x * 20u);
            p[1] = static_cast<u8>(50u + y * 60u);
            p[2] = 200u;
            p[3] = 255u;
        }
    }
    for (u32 y = 0; y < 2u; ++y) {
        for (u32 x = 0; x < 3u; ++x) {
            u8* p = stagingData + 128u + y * 14u + x * 4u;
            p[0] = 240u;
            p[1] = static_cast<u8>(30u + x * 50u);
            p[2] = static_cast<u8>(40u + y * 80u);
            p[3] = 255u;
        }
    }
    BufferDesc stageDesc;
    stageDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    stageDesc.memory = MemoryType::Auto;
    stageDesc.size = sizeof(stagingData);
    Result<BufferHandle> stageBuf = device.CreateBuffer(stageDesc);
    NOVA_GL_CHECK(context, stageBuf.IsOk());
    if (stageBuf.IsErr()) {
        return;
    }
    NOVA_GL_CHECK(context, device.WriteBuffer(stageBuf.Value(), 0, Span<const u8>(stagingData, sizeof(stagingData))).IsOk());

    const WebGL2SyncStats syncBefore = device.GetSyncStats();
    Result<CommandEncoder> encRes = MakeEncoder(device, allocator, "pbo_copy");
    NOVA_GL_CHECK(context, encRes.IsOk());
    if (encRes.IsOk()) {
        CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
        BufferTextureCopy c1;
        c1.buffer = stageBuf.Value();
        c1.bufferOffset = 0;
        c1.bytesPerRow = 28;
        c1.rowsPerImage = 3;
        c1.texture = tex;
        c1.origin = Origin3D{3, 2, 0};
        c1.extent = Extent3D{5, 3, 1};
        BufferTextureCopy c2;
        c2.buffer = stageBuf.Value();
        c2.bufferOffset = 128;
        c2.bytesPerRow = 14;
        c2.rowsPerImage = 2;
        c2.texture = tex;
        c2.origin = Origin3D{10, 6, 0};
        c2.extent = Extent3D{3, 2, 1};
        Result<void> step = enc.CopyBufferToTexture(c1);
        if (step.IsOk()) step = enc.CopyBufferToTexture(c2);
        NOVA_GL_CHECK(context, step.IsOk());
        const Result<void> sub = step.IsOk() ? FinishAndSubmit(device, enc) : step;
        NOVA_GL_CHECK(context, sub.IsOk());
        if (sub.IsErr()) {
            PrintDeviceError("GL12.PboSubmit", sub.GetError());
        }
    }
    const WebGL2SyncStats syncAfterPbo = device.GetSyncStats();
    NOVA_GL_CHECK(context, syncAfterPbo.pboTextureUploads == syncBefore.pboTextureUploads + 2u);
    NOVA_GL_CHECK(context, syncAfterPbo.bufferReadbacks == syncBefore.bufferReadbacks);
    printf("GL12_PBO uploads=%llu readbacks=%llu\n",
           static_cast<unsigned long long>(syncAfterPbo.pboTextureUploads - syncBefore.pboTextureUploads),
           static_cast<unsigned long long>(syncAfterPbo.bufferReadbacks - syncBefore.bufferReadbacks));

    // Alternating CPU WriteTexturePixels right after PBO upload (must unbind GL_PIXEL_UNPACK_BUFFER!).
    u8 cpuPatch[3 * 2 * 4];
    FillSolidRGBA(cpuPatch, 3, 2, 77, 188, 99, 255);
    WebGL2TextureUpload cpuUp;
    cpuUp.texture = tex;
    cpuUp.originX = 1;
    cpuUp.originY = 9;
    cpuUp.width = 3;
    cpuUp.height = 2;
    cpuUp.depth = 1;
    NOVA_GL_CHECK(context, device.WriteTexturePixels(cpuUp, Span<const u8>(cpuPatch, sizeof(cpuPatch))).IsOk());
    NOVA_GL_CHECK(context, device.GetSyncStats().cpuTextureUploads == syncAfterPbo.cpuTextureUploads + 1u);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // Readback & verify both PBO dirty rects, CPU patch, AND untouched neighbors!
    static u8 readPixels[16 * 12 * 4];
    NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(tex, 0, Span<u8>(readPixels, sizeof(readPixels))).IsOk());
    // Untouched corner & neighbor checks
    NOVA_GL_CHECK(context, PixelMatches(readPixels, 0, 10, 20, 30, 255, 0));
    NOVA_GL_CHECK(context, PixelMatches(readPixels, 2 * 16 + 2, 10, 20, 30, 255, 0));
    NOVA_GL_CHECK(context, PixelMatches(readPixels, 2 * 16 + 8, 10, 20, 30, 255, 0));
    // PBO rect 1 (origin 3,2; 5x3)
    for (u32 y = 0; y < 3u; ++y) {
        for (u32 x = 0; x < 5u; ++x) {
            NOVA_GL_CHECK(context, PixelMatches(readPixels, (2u + y) * 16u + (3u + x),
                                                static_cast<u8>(100u + x * 20u),
                                                static_cast<u8>(50u + y * 60u), 200u, 255u, 0));
        }
    }
    // PBO rect 2 (origin 10,6; 3x2, non-pixel-aligned bytesPerRow=14)
    for (u32 y = 0; y < 2u; ++y) {
        for (u32 x = 0; x < 3u; ++x) {
            NOVA_GL_CHECK(context, PixelMatches(readPixels, (6u + y) * 16u + (10u + x),
                                                240u, static_cast<u8>(30u + x * 50u),
                                                static_cast<u8>(40u + y * 80u), 255u, 0));
        }
    }
    // CPU alternating patch (origin 1,9; 3x2)
    NOVA_GL_CHECK(context, PixelMatches(readPixels, 9 * 16 + 1, 77, 188, 99, 255, 0));
    NOVA_GL_CHECK(context, PixelMatches(readPixels, 10 * 16 + 3, 77, 188, 99, 255, 0));

    // Negative: CopyBufferToTexture from index buffer must be rejected cleanly.
    if (idxBuf.IsOk()) {
        Result<CommandEncoder> badEncRes = MakeEncoder(device, allocator, "pbo_idx_bad");
        if (badEncRes.IsOk()) {
            CommandEncoder badEnc = static_cast<CommandEncoder&&>(badEncRes.Value());
            BufferTextureCopy badCopy;
            badCopy.buffer = idxBuf.Value();
            badCopy.texture = tex;
            badCopy.extent = Extent3D{2, 1, 1};
            Result<void> s = badEnc.CopyBufferToTexture(badCopy);
            Result<void> sub = s.IsOk() ? FinishAndSubmit(device, badEnc) : s;
            NOVA_GL_CHECK(context, sub.IsErr());
            NOVA_GL_CHECK(context, device.PollGlError() == 0);
        }
    }
}

void CaseGl13(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // 1. Default FBO 0 acquisition & presentation via RenderPass with Direct orientation.
    const size_t texBefore = device.LiveTextureCount();
    const size_t viewBefore = device.LiveTextureViewCount();
    Result<WebGL2DefaultFramebuffer> fbRes = device.AcquireDefaultFramebuffer();
    NOVA_GL_CHECK(context, fbRes.IsOk());
    if (fbRes.IsErr()) {
        PrintDeviceError("GL13.AcquireDefaultFramebuffer", fbRes.GetError());
        return;
    }
    const WebGL2DefaultFramebuffer defFb = fbRes.Value();
    NOVA_GL_CHECK(context, defFb.colorTexture.IsValid() && defFb.colorView.IsValid());
    NOVA_GL_CHECK(context, device.IsDefaultFramebufferView(defFb.colorView));
    NOVA_GL_CHECK(context, defFb.width == device.GetContextInfo().drawingBufferWidth &&
                                   defFb.height == device.GetContextInfo().drawingBufferHeight);

    Result<PipelineLayoutHandle> emptyLayout = MakePipelineLayout(device, nullptr, 0);
    Result<BufferHandle> quadBuf = MakeFloatBuffer(device, kQuadUV, 16);
    NOVA_GL_CHECK(context, emptyLayout.IsOk() && quadBuf.IsOk());
    if (emptyLayout.IsErr() || quadBuf.IsErr()) {
        (void)device.ReleaseDefaultFramebuffer();
        return;
    }

    static constexpr char kOffscreenFlippedVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    gl_Position = vec4(aPos.x, -aPos.y, 0.0, 1.0);
    vUV = aUV;
}
)GLSL";

    Result<ShaderModuleHandle> directVs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex, StringView(kFullUVVS)));
    Result<ShaderModuleHandle> flipVs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex, StringView(kOffscreenFlippedVS)));
    Result<ShaderModuleHandle> quadFs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment, StringView(kQuadrantFS)));
    NOVA_GL_CHECK(context, directVs.IsOk() && flipVs.IsOk() && quadFs.IsOk());
    if (directVs.IsErr() || flipVs.IsErr() || quadFs.IsErr()) {
        (void)device.ReleaseDefaultFramebuffer();
        return;
    }

    VertexBufferLayout vbLayout{0, 16, false};
    VertexAttribute attrs[2] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
    };
    ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);

    PipelineProgramDesc directPd;
    directPd.targetBackend = BackendType::WebGL2;
    directPd.outputOrientation = PipelineOutputOrientation::Direct;
    RenderPipelineDesc directPipeDesc;
    directPipeDesc.label = StringView("gl13_direct");
    directPipeDesc.layout = emptyLayout.Value();
    directPipeDesc.vertexShader = directVs.Value();
    directPipeDesc.fragmentShader = quadFs.Value();
    directPipeDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&vbLayout, 1);
    directPipeDesc.vertexLayout.attributes = Span<const VertexAttribute>(attrs, 2);
    directPipeDesc.primitive.topology = PrimitiveTopology::TriangleStrip;
    directPipeDesc.primitive.cullMode = CullMode::None;
    directPipeDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1);
    directPipeDesc.programDesc = &directPd;
    Result<RenderPipelineHandle> directPipe = device.CreateRenderPipeline(directPipeDesc);

    PipelineProgramDesc offscreenPd;
    offscreenPd.targetBackend = BackendType::WebGL2;
    offscreenPd.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
    RenderPipelineDesc offscreenPipeDesc = directPipeDesc;
    offscreenPipeDesc.label = StringView("gl13_offscreen");
    offscreenPipeDesc.vertexShader = flipVs.Value();
    offscreenPipeDesc.programDesc = &offscreenPd;
    Result<RenderPipelineHandle> offscreenPipe = device.CreateRenderPipeline(offscreenPipeDesc);
    NOVA_GL_CHECK(context, directPipe.IsOk() && offscreenPipe.IsOk());

    if (directPipe.IsOk() && offscreenPipe.IsOk()) {
        const u64 fbo0Before = device.GetSyncStats().defaultFramebufferPasses;
        ColorF black{0.0f, 0.0f, 0.0f, 1.0f};
        Result<void> drawnFbo0 = DrawFullscreenAndSubmit(
                device, allocator, directPipe.Value(), BindGroupHandle{}, false, quadBuf.Value(), 4, 1,
                defFb.colorView, defFb.width, defFb.height, black);
        NOVA_GL_CHECK(context, drawnFbo0.IsOk());
        NOVA_GL_CHECK(context, device.GetSyncStats().defaultFramebufferPasses == fbo0Before + 1u);

        const size_t fboBytes = static_cast<size_t>(defFb.width) * defFb.height * 4u;
        void* fboMem = allocator.AllocateRaw(fboBytes, 8);
        NOVA_GL_CHECK(context, fboMem != nullptr);
        if (fboMem != nullptr) {
            u8* fboPixels = static_cast<u8*>(fboMem);
            NOVA_GL_CHECK(context, device.ReadDefaultFramebufferRGBA8TopLeft(Span<u8>(fboPixels, fboBytes)).IsOk());
            NOVA_GL_CHECK(context, PixelMatches(fboPixels, 0, 255, 0, 0, 255, 0));
            NOVA_GL_CHECK(context, PixelMatches(fboPixels, defFb.width - 1u, 0, 255, 0, 255, 0));
            NOVA_GL_CHECK(context, PixelMatches(fboPixels, (defFb.height - 1u) * defFb.width, 0, 0, 255, 255, 0));
            NOVA_GL_CHECK(context, PixelMatches(fboPixels, (defFb.height - 1u) * defFb.width + (defFb.width - 1u), 255, 255, 0, 255, 0));
            (void)allocator.DeallocateRaw(fboMem, fboBytes, 8);
        }

        // Negative: OffscreenFbo pipeline rejected on Default FBO 0 pass!
        Result<void> wrongOnFbo0 = DrawFullscreenAndSubmit(
                device, allocator, offscreenPipe.Value(), BindGroupHandle{}, false, quadBuf.Value(), 4, 1,
                defFb.colorView, defFb.width, defFb.height, black);
        NOVA_GL_CHECK(context, wrongOnFbo0.IsErr());

        // OffscreenFbo pipeline succeeds on offscreen target and reads back top-left directly!
        TextureHandle offTex{};
        TextureViewHandle offView{};
        NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, offTex, offView));
        Result<void> drawnOff = DrawFullscreenAndSubmit(
                device, allocator, offscreenPipe.Value(), BindGroupHandle{}, false, quadBuf.Value(), 4, 1,
                offView, 16, 16, black);
        NOVA_GL_CHECK(context, drawnOff.IsOk());
        static u8 offPixels[16 * 16 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(offTex, 0, Span<u8>(offPixels, sizeof(offPixels))).IsOk());
        NOVA_GL_CHECK(context, PixelMatches(offPixels, 0, 255, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(offPixels, 15, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(offPixels, 15 * 16, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(offPixels, 15 * 16 + 15, 255, 255, 0, 255, 0));

        // Negative: Direct pipeline rejected on Offscreen FBO pass!
        Result<void> wrongOnOff = DrawFullscreenAndSubmit(
                device, allocator, directPipe.Value(), BindGroupHandle{}, false, quadBuf.Value(), 4, 1,
                offView, 16, 16, black);
        NOVA_GL_CHECK(context, wrongOnOff.IsErr());

        // Negative: Mixing Default FBO 0 colorView with offscreen depth view rejected!
        TextureDesc dDesc = Texture2DDesc(defFb.width, defFb.height, Format::D32Float, TextureUsage::DepthStencilAttachment);
        Result<TextureHandle> dTex = device.CreateTexture(dDesc);
        if (dTex.IsOk()) {
            Result<TextureViewHandle> dView = device.CreateTextureView(dTex.Value(), DefaultViewDesc(TextureAspect::Depth));
            if (dView.IsOk()) {
                WebGL2FramebufferDesc mixedFb;
                mixedFb.colorViews[0] = defFb.colorView;
                mixedFb.colorCount = 1;
                mixedFb.depthView = dView.Value();
                NOVA_GL_CHECK(context, device.ValidateFramebufferAttachments(mixedFb).IsErr());
            }
        }
    }

    NOVA_GL_CHECK(context, device.WaitIdle().IsOk());
    NOVA_GL_CHECK(context, device.ReleaseDefaultFramebuffer().IsOk());
    NOVA_GL_CHECK(context, device.WaitIdle().IsOk());
    NOVA_GL_CHECK(context, device.LiveTextureCount() >= texBefore); // offscreen targets remain live
    NOVA_GL_CHECK(context, !device.IsDefaultFramebufferView(defFb.colorView));
    (void)viewBefore;
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl14(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // Stencil mask write (left half = 1) followed by Equal==1 green draw across full screen.
    TextureHandle colorTex{};
    TextureViewHandle colorView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, colorTex, colorView));
    TextureDesc dsDesc = Texture2DDesc(16, 16, Format::D24UnormS8Uint, TextureUsage::DepthStencilAttachment);
    Result<TextureHandle> dsTex = device.CreateTexture(dsDesc);
    NOVA_GL_CHECK(context, dsTex.IsOk());
    if (dsTex.IsErr()) {
        return;
    }
    Result<TextureViewHandle> dsView = device.CreateTextureView(dsTex.Value(), DefaultViewDesc(TextureAspect::All));
    NOVA_GL_CHECK(context, dsView.IsOk());
    if (dsView.IsErr()) {
        return;
    }

    const float leftHalfQuad[8] = {
            -1.0f, -1.0f,
             0.0f, -1.0f,
            -1.0f,  1.0f,
             0.0f,  1.0f,
    };
    Result<BufferHandle> leftBuf = MakeFloatBuffer(device, leftHalfQuad, 8);
    Result<BufferHandle> fullBuf = MakeFloatBuffer(device, kFullPosQuad, 8);
    Result<PipelineLayoutHandle> emptyLayout = MakePipelineLayout(device, nullptr, 0);
    Result<ShaderModuleHandle> vs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex, StringView(kFullPosVS)));
    Result<ShaderModuleHandle> fs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment, StringView(kGreenFS)));
    NOVA_GL_CHECK(context, leftBuf.IsOk() && fullBuf.IsOk() && emptyLayout.IsOk() && vs.IsOk() && fs.IsOk());
    if (leftBuf.IsErr() || fullBuf.IsErr() || emptyLayout.IsErr() || vs.IsErr() || fs.IsErr()) {
        return;
    }

    VertexBufferLayout vbLayout{0, 8, false};
    VertexAttribute posAttr{0, 0, VertexFormat::Float32x2, 0};

    ColorTargetState noColorWrite = MakeColorTarget(Format::RGBA8Unorm, false, BlendFactor::One, BlendFactor::Zero,
                                                    BlendOp::Add, 0x00u);
    RenderPipelineDesc writeMaskDesc;
    writeMaskDesc.label = StringView("gl14_stencil_write");
    writeMaskDesc.layout = emptyLayout.Value();
    writeMaskDesc.vertexShader = vs.Value();
    writeMaskDesc.fragmentShader = fs.Value();
    writeMaskDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&vbLayout, 1);
    writeMaskDesc.vertexLayout.attributes = Span<const VertexAttribute>(&posAttr, 1);
    writeMaskDesc.primitive.topology = PrimitiveTopology::TriangleStrip;
    writeMaskDesc.primitive.cullMode = CullMode::None;
    writeMaskDesc.colorTargets = Span<const ColorTargetState>(&noColorWrite, 1);
    writeMaskDesc.depthStencil.format = Format::D24UnormS8Uint;
    writeMaskDesc.depthStencil.depthWriteEnabled = false;
    writeMaskDesc.depthStencil.depthCompare = CompareOp::Always;
    writeMaskDesc.depthStencil.stencilEnabled = true;
    writeMaskDesc.depthStencil.stencilReadMask = 0xFFu;
    writeMaskDesc.depthStencil.stencilWriteMask = 0xFFu;
    writeMaskDesc.depthStencil.stencilReference = 1u;
    writeMaskDesc.depthStencil.stencilFront = StencilFaceState{CompareOp::Always, StencilOp::Keep, StencilOp::Keep, StencilOp::Replace};
    writeMaskDesc.depthStencil.stencilBack = writeMaskDesc.depthStencil.stencilFront;

    ColorTargetState fullColorWrite = MakeColorTarget(Format::RGBA8Unorm);
    RenderPipelineDesc testMaskDesc = writeMaskDesc;
    testMaskDesc.label = StringView("gl14_stencil_test");
    testMaskDesc.colorTargets = Span<const ColorTargetState>(&fullColorWrite, 1);
    testMaskDesc.depthStencil.stencilWriteMask = 0x00u;
    testMaskDesc.depthStencil.stencilFront = StencilFaceState{CompareOp::Equal, StencilOp::Keep, StencilOp::Keep, StencilOp::Keep};
    testMaskDesc.depthStencil.stencilBack = testMaskDesc.depthStencil.stencilFront;

    Result<RenderPipelineHandle> writePipe = device.CreateRenderPipeline(writeMaskDesc);
    Result<RenderPipelineHandle> testPipe = device.CreateRenderPipeline(testMaskDesc);
    NOVA_GL_CHECK(context, writePipe.IsOk() && testPipe.IsOk());
    if (writePipe.IsErr() || testPipe.IsErr()) {
        return;
    }

    const u64 stencilBefore = device.GetStateCacheStats().stencilApplies;
    Result<CommandEncoder> encRes = MakeEncoder(device, allocator, "gl14_stencil");
    NOVA_GL_CHECK(context, encRes.IsOk());
    if (encRes.IsOk()) {
        CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
        RenderPassColorAttachment ca;
        ca.view = colorView;
        ca.loadOp = LoadOp::Clear;
        ca.storeOp = StoreOp::Store;
        ca.clearValue = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
        RenderPassDepthStencilAttachment dsa;
        dsa.view = dsView.Value();
        dsa.depthLoadOp = LoadOp::Clear;
        dsa.depthStoreOp = StoreOp::Store;
        dsa.depthClearValue = 1.0f;
        dsa.stencilLoadOp = LoadOp::Clear;
        dsa.stencilStoreOp = StoreOp::Store;
        dsa.stencilClearValue = 0u;
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
        pass.depthStencil = &dsa;
        ViewportRect vp{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f};
        Rect2D sc{0, 0, 16, 16};
        Result<void> s = enc.BeginRenderPass(pass);
        if (s.IsOk()) s = enc.SetViewport(vp);
        if (s.IsOk()) s = enc.SetScissor(sc);
        if (s.IsOk()) s = enc.SetPipeline(writePipe.Value());
        if (s.IsOk()) s = enc.SetVertexBuffer(0, leftBuf.Value(), 0);
        if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
        if (s.IsOk()) s = enc.SetPipeline(testPipe.Value());
        if (s.IsOk()) s = enc.SetVertexBuffer(0, fullBuf.Value(), 0);
        if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
        if (s.IsOk()) s = enc.EndRenderPass();
        NOVA_GL_CHECK(context, s.IsOk());
        NOVA_GL_CHECK(context, (s.IsOk() ? FinishAndSubmit(device, enc) : s).IsOk());
    }
    NOVA_GL_CHECK(context, device.GetStateCacheStats().stencilApplies >= stencilBefore + 2u);
    static u8 pixels[16 * 16 * 4];
    NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(colorTex, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
    NOVA_GL_CHECK(context, PixelMatches(pixels, 8 * 16 + 3, 0, 255, 0, 255, 0));
    NOVA_GL_CHECK(context, PixelMatches(pixels, 8 * 16 + 12, 0, 0, 0, 255, 0));
    PrintPixel("GL14_STENCIL_INSIDE", pixels, 8 * 16 + 3);
    PrintPixel("GL14_STENCIL_OUTSIDE", pixels, 8 * 16 + 12);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl15(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // 1. Single-Image Dual-Sampler (Nearest + Linear in SAME draw via explicit PipelineProgramDesc) + shared UBO.
    static constexpr char kDualSamplerVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
void main() { gl_Position = vec4(aPos.x, -aPos.y, 0.0, 1.0); }
)GLSL";
    static constexpr char kDualSamplerFS[] = R"GLSL(#version 300 es
precision highp float;
layout(std140) uniform DualParams { vec4 uvAndScale; };
uniform sampler2D uNear;
uniform sampler2D uLin;
out vec4 color;
void main() {
    float n = texture(uNear, uvAndScale.xy).r * uvAndScale.z;
    float l = texture(uLin, uvAndScale.xy).r * uvAndScale.z;
    color = vec4(n, l, 0.0, 1.0);
}
)GLSL";

    u8 twoPx[8] = {0, 0, 0, 255, 255, 255, 255, 255};
    TextureHandle srcTex{};
    TextureViewHandle srcView{};
    NOVA_GL_CHECK(context, MakeSampledTexture(device, 2, 1, Format::RGBA8Unorm, twoPx, 0, srcTex, srcView));

    SamplerDesc nearDesc;
    nearDesc.minFilter = FilterMode::Nearest;
    nearDesc.magFilter = FilterMode::Nearest;
    nearDesc.mipmapFilter = FilterMode::Nearest;
    SamplerDesc linDesc;
    linDesc.minFilter = FilterMode::Linear;
    linDesc.magFilter = FilterMode::Linear;
    linDesc.mipmapFilter = FilterMode::Linear;
    Result<SamplerHandle> nearSamp = device.CreateSampler(nearDesc);
    Result<SamplerHandle> linSamp = device.CreateSampler(linDesc);
    NOVA_GL_CHECK(context, nearSamp.IsOk() && linSamp.IsOk());

    float params[4] = {0.375f, 0.5f, 1.0f, 0.0f};
    BufferDesc uboDesc;
    uboDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    uboDesc.memory = MemoryType::Auto;
    uboDesc.size = sizeof(params);
    Result<BufferHandle> uboBuf = device.CreateBuffer(uboDesc);
    NOVA_GL_CHECK(context, uboBuf.IsOk());
    if (uboBuf.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(uboBuf.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(params), sizeof(params))).IsOk());
    }

    BindingLayoutEntry bglEntries[4] = {
            {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {1, BindingType::Sampler, ShaderStage::Fragment, 1},
            {2, BindingType::Sampler, ShaderStage::Fragment, 1},
            {3, BindingType::UniformBuffer, ShaderStage::Fragment, 1},
    };
    Result<BindGroupLayoutHandle> bgl = MakeLayout(device, 0, bglEntries, 4);
    NOVA_GL_CHECK(context, bgl.IsOk());
    if (bgl.IsErr() || nearSamp.IsErr() || linSamp.IsErr() || uboBuf.IsErr()) {
        return;
    }
    Result<PipelineLayoutHandle> pl = MakePipelineLayout(device, &bgl.Value(), 1);
    BindGroupEntry bgEntries[4] = {
            {0, BindGroupResource::FromTextureView(srcView)},
            {1, BindGroupResource::FromSampler(nearSamp.Value())},
            {2, BindGroupResource::FromSampler(linSamp.Value())},
            {3, BindGroupResource::FromBuffer(uboBuf.Value(), 0, sizeof(params))},
    };
    Result<BindGroupHandle> bg = MakeBindGroup(device, bgl.Value(), bgEntries, 4);
    Result<BufferHandle> quadBuf = MakeFloatBuffer(device, kFullPosQuad, 8);
    Result<ShaderModuleHandle> vs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex, StringView(kDualSamplerVS)));
    Result<ShaderModuleHandle> fs = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment, StringView(kDualSamplerFS)));
    NOVA_GL_CHECK(context, pl.IsOk() && bg.IsOk() && quadBuf.IsOk() && vs.IsOk() && fs.IsOk());
    if (pl.IsOk() && bg.IsOk() && quadBuf.IsOk() && vs.IsOk() && fs.IsOk()) {
        PipelineUniformBlockMapping uboMap;
        uboMap.group = 0;
        uboMap.binding = 3;
        uboMap.bindingPoint = 0;
        uboMap.visibility = ShaderStage::Fragment;
        uboMap.byteSize = 16;
        uboMap.aliasCount = 1;
        uboMap.aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("DualParams"), false};

        PipelineCombinedSamplerMapping combMaps[2];
        combMaps[0].imageGroup = 0;
        combMaps[0].imageBinding = 0;
        combMaps[0].samplerGroup = 0;
        combMaps[0].samplerBinding = 1;
        combMaps[0].textureUnit = 0;
        combMaps[0].visibility = ShaderStage::Fragment;
        combMaps[0].aliasCount = 1;
        combMaps[0].aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("uNear"), false};
        combMaps[1].imageGroup = 0;
        combMaps[1].imageBinding = 0;
        combMaps[1].samplerGroup = 0;
        combMaps[1].samplerBinding = 2;
        combMaps[1].textureUnit = 1;
        combMaps[1].visibility = ShaderStage::Fragment;
        combMaps[1].aliasCount = 1;
        combMaps[1].aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("uLin"), false};

        PipelineProgramDesc pd;
        pd.targetBackend = BackendType::WebGL2;
        pd.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
        pd.uniformBlocks = Span<const PipelineUniformBlockMapping>(&uboMap, 1);
        pd.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(combMaps, 2);

        VertexBufferLayout vbLayout{0, 8, false};
        VertexAttribute posAttr{0, 0, VertexFormat::Float32x2, 0};
        ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
        RenderPipelineDesc pipeDesc;
        pipeDesc.label = StringView("gl15_dual_sampler");
        pipeDesc.layout = pl.Value();
        pipeDesc.vertexShader = vs.Value();
        pipeDesc.fragmentShader = fs.Value();
        pipeDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&vbLayout, 1);
        pipeDesc.vertexLayout.attributes = Span<const VertexAttribute>(&posAttr, 1);
        pipeDesc.primitive.topology = PrimitiveTopology::TriangleStrip;
        pipeDesc.primitive.cullMode = CullMode::None;
        pipeDesc.colorTargets = Span<const ColorTargetState>(&ct, 1);
        pipeDesc.programDesc = &pd;
        Result<RenderPipelineHandle> dualPipe = device.CreateRenderPipeline(pipeDesc);
        NOVA_GL_CHECK(context, dualPipe.IsOk());
        if (dualPipe.IsOk()) {
            TextureHandle outTex{};
            TextureViewHandle outView{};
            NOVA_GL_CHECK(context, MakeTarget(device, 4, 4, outTex, outView));
            NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, dualPipe.Value(), bg.Value(), true,
                                                           quadBuf.Value(), 4, 1, outView, 4, 4,
                                                           ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
            static u8 pixels[4 * 4 * 4];
            NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(outTex, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
            PrintPixel("GL15_DUAL_SAMPLER", pixels, 5);
            NOVA_GL_CHECK(context, PixelMatches(pixels, 5, 0, 64, 0, 255, 2));

            // Exercise table growth with 65 simultaneous groups, then draw with the newest group.
            const size_t initialLive = device.LiveBindGroupCount();
            BindGroupHandle extra[64]{};
            size_t created = 0;
            for (; created < 64; ++created) {
                Result<BindGroupHandle> group = MakeBindGroup(device, bgl.Value(), bgEntries, 4);
                if (group.IsErr()) {
                    PrintDeviceError("GL15.GroupGrowth", group.GetError());
                    break;
                }
                extra[created] = group.Value();
            }
            NOVA_GL_CHECK(context, created == 64 && device.LiveBindGroupCount() == initialLive + 64);
            if (created == 64) {
                NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, dualPipe.Value(), extra[63], true,
                                                               quadBuf.Value(), 4, 1, outView, 4, 4,
                                                               ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
                NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(outTex, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
                NOVA_GL_CHECK(context, PixelMatches(pixels, 5, 0, 64, 0, 255, 2));
            }
            for (size_t i = 0; i < created; ++i) {
                NOVA_GL_CHECK(context, device.DestroyBindGroup(extra[i]).IsOk());
            }
            NOVA_GL_CHECK(context, device.LiveBindGroupCount() == initialLive);
        } else {
            PrintDeviceError("GL15.DualPipe", dualPipe.GetError());
        }
    }

    // 2. Mipmap generation + sub-mip TextureView sampling.
    TextureDesc mipDesc = Texture2DDesc(4, 4, Format::RGBA8Unorm,
                                        TextureUsage::Sampled | TextureUsage::CopyDst | TextureUsage::ColorAttachment);
    mipDesc.mipLevels = 3;
    Result<TextureHandle> mipTex = device.CreateTexture(mipDesc);
    NOVA_GL_CHECK(context, mipTex.IsOk());
    if (mipTex.IsOk()) {
        u8 mip0[4 * 4 * 4];
        FillSolidRGBA(mip0, 4, 4, 200, 100, 50, 255);
        WebGL2TextureUpload up0;
        up0.texture = mipTex.Value();
        up0.mipLevel = 0;
        up0.width = 4;
        up0.height = 4;
        up0.depth = 1;
        NOVA_GL_CHECK(context, device.WriteTexturePixels(up0, Span<const u8>(mip0, sizeof(mip0))).IsOk());
        NOVA_GL_CHECK(context, device.GenerateMipmaps(mipTex.Value()).IsOk());

        // Overwrite mip 1 with distinct color and sample via mip-1-only TextureView.
        u8 mip1[2 * 2 * 4];
        FillSolidRGBA(mip1, 2, 2, 0, 255, 128, 255);
        WebGL2TextureUpload up1;
        up1.texture = mipTex.Value();
        up1.mipLevel = 1;
        up1.width = 2;
        up1.height = 2;
        up1.depth = 1;
        NOVA_GL_CHECK(context, device.WriteTexturePixels(up1, Span<const u8>(mip1, sizeof(mip1))).IsOk());

        TextureViewDesc v1Desc = DefaultViewDesc(TextureAspect::Color);
        v1Desc.range.baseMipLevel = 1;
        v1Desc.range.mipLevelCount = 1;
        Result<TextureViewHandle> mip1View = device.CreateTextureView(mipTex.Value(), v1Desc);
        NOVA_GL_CHECK(context, mip1View.IsOk());
        if (mip1View.IsOk()) {
            BindingLayoutEntry mEntries[2] = {
                    {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                    {1, BindingType::Sampler, ShaderStage::Fragment, 1},
            };
            Result<BindGroupLayoutHandle> mBgl = MakeLayout(device, 0, mEntries, 2);
            Result<PipelineLayoutHandle> mPl = mBgl.IsOk() ? MakePipelineLayout(device, &mBgl.Value(), 1)
                                                           : Result<PipelineLayoutHandle>::Failure(mBgl.GetError());
            BindGroupEntry mBgEntries[2] = {
                    {0, BindGroupResource::FromTextureView(mip1View.Value())},
                    {1, BindGroupResource::FromSampler(linSamp.Value())},
            };
            Result<BindGroupHandle> mBg = mBgl.IsOk() ? MakeBindGroup(device, mBgl.Value(), mBgEntries, 2)
                                                      : Result<BindGroupHandle>::Failure(mBgl.GetError());
            Result<BufferHandle> uvQuad = MakeFloatBuffer(device, kQuadUVTopLeft, 16);
            VertexBufferLayout vbL{0, 16, false};
            VertexAttribute attrs[2] = {{0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Float32x2, 8}};
            ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
            Result<RenderPipelineHandle> mPipe = mPl.IsOk()
                    ? MakePipeline(device, mPl.Value(), kFullUVVS, kTexturedColorFS, &vbL, 1, attrs, 2, &ct, 1)
                    : Result<RenderPipelineHandle>::Failure(mPl.GetError());
            TextureHandle outMipTex{};
            TextureViewHandle outMipView{};
            NOVA_GL_CHECK(context, MakeTarget(device, 4, 4, outMipTex, outMipView));
            if (mBg.IsOk() && mPipe.IsOk() && uvQuad.IsOk()) {
                NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, mPipe.Value(), mBg.Value(), true,
                                                               uvQuad.Value(), 4, 1, outMipView, 4, 4,
                                                               ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
                static u8 mipOut[4 * 4 * 4];
                NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(outMipTex, 0, Span<u8>(mipOut, sizeof(mipOut))).IsOk());
                PrintPixel("GL15_MIP1_SAMPLE", mipOut, 5);
                NOVA_GL_CHECK(context, PixelMatches(mipOut, 5, 0, 255, 128, 255, 1));
            }
        }
    }

    // 3. Multi-sampler explicit PipelineProgramDesc & legacy pairing negative vectors (NV-1 .. NV-8).
    {
        VertexBufferLayout nvVbl{0, 16, false};
        VertexAttribute nvAttrs[2] = {{0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Float32x2, 8}};
        ColorTargetState nvCt = MakeColorTarget(Format::RGBA8Unorm);

        // NV-1: Legacy 2 tex + 1 samp (programDesc=nullptr) MUST fail.
        BindingLayoutEntry nv1Entries[3] = {
                {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {1, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {2, BindingType::Sampler, ShaderStage::Fragment, 1},
        };
        Result<BindGroupLayoutHandle> nv1Bgl = MakeLayout(device, 0, nv1Entries, 3);
        if (nv1Bgl.IsOk()) {
            Result<PipelineLayoutHandle> nv1Pl = MakePipelineLayout(device, &nv1Bgl.Value(), 1);
            if (nv1Pl.IsOk()) {
                Result<RenderPipelineHandle> nv1Pipe = MakePipeline(
                        device, nv1Pl.Value(), kFullUVVS, kTwoTextureFS, &nvVbl, 1, nvAttrs, 2, &nvCt, 1);
                NOVA_GL_CHECK(context, nv1Pipe.IsErr());
            }
        }

        // NV-2: Legacy cross-group tex/samp (G0:{0:Tex}, G1:{0:Samp}) MUST fail.
        BindingLayoutEntry nv2G0{0, BindingType::SampledTexture, ShaderStage::Fragment, 1};
        BindingLayoutEntry nv2G1{0, BindingType::Sampler, ShaderStage::Fragment, 1};
        Result<BindGroupLayoutHandle> nv2Bgl0 = MakeLayout(device, 0, &nv2G0, 1);
        Result<BindGroupLayoutHandle> nv2Bgl1 = MakeLayout(device, 1, &nv2G1, 1);
        if (nv2Bgl0.IsOk() && nv2Bgl1.IsOk()) {
            BindGroupLayoutHandle groups[2] = {nv2Bgl0.Value(), nv2Bgl1.Value()};
            Result<PipelineLayoutHandle> nv2Pl = MakePipelineLayout(device, groups, 2);
            if (nv2Pl.IsOk()) {
                Result<RenderPipelineHandle> nv2Pipe = MakePipeline(
                        device, nv2Pl.Value(), kFullUVVS, kTexturedColorFS, &nvVbl, 1, nvAttrs, 2, &nvCt, 1);
                NOVA_GL_CHECK(context, nv2Pipe.IsErr());
            }
        }

        // NV-3: Legacy 2-tex layout with only 1 active sampler uniform MUST fail.
        BindingLayoutEntry nv3Entries[4] = {
                {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {1, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {2, BindingType::Sampler, ShaderStage::Fragment, 1},
                {3, BindingType::Sampler, ShaderStage::Fragment, 1},
        };
        Result<BindGroupLayoutHandle> nv3Bgl = MakeLayout(device, 0, nv3Entries, 4);
        if (nv3Bgl.IsOk()) {
            Result<PipelineLayoutHandle> nv3Pl = MakePipelineLayout(device, &nv3Bgl.Value(), 1);
            if (nv3Pl.IsOk()) {
                Result<RenderPipelineHandle> nv3Pipe = MakePipeline(
                        device, nv3Pl.Value(), kFullUVVS, kTexturedColorFS, &nvVbl, 1, nvAttrs, 2, &nvCt, 1);
                NOVA_GL_CHECK(context, nv3Pipe.IsErr());
            }
        }

        // NV-4: Legacy interleaved {0:Sampler, 1:Tex} assigns dense unit 0 and renders cleanly!
        BindingLayoutEntry nv4Entries[2] = {
                {0, BindingType::Sampler, ShaderStage::Fragment, 1},
                {1, BindingType::SampledTexture, ShaderStage::Fragment, 1},
        };
        Result<BindGroupLayoutHandle> nv4Bgl = MakeLayout(device, 0, nv4Entries, 2);
        if (nv4Bgl.IsOk()) {
            Result<PipelineLayoutHandle> nv4Pl = MakePipelineLayout(device, &nv4Bgl.Value(), 1);
            if (nv4Pl.IsOk()) {
                Result<RenderPipelineHandle> nv4Pipe = MakePipeline(
                        device, nv4Pl.Value(), kFullUVVS, kTexturedColorFS, &nvVbl, 1, nvAttrs, 2, &nvCt, 1);
                NOVA_GL_CHECK(context, nv4Pipe.IsOk());
                // NV-8: Legacy RecompilePipeline adding extra sampler beyond bindingPlan MUST fail & preserve old.
                if (nv4Pipe.IsOk()) {
                    Result<void> nv8Recomp = device.RecompilePipeline(
                            nv4Pipe.Value(), StringView(kFullUVVS), StringView(kTwoTextureFS));
                    NOVA_GL_CHECK(context, nv8Recomp.IsErr() && nv8Recomp.Code() == ErrorCode::InvalidState);
                }
            }
        }

        // NV-5, NV-6, NV-7: Explicit PipelineProgramDesc strictness checks.
        if (pl.IsOk() && vs.IsOk() && fs.IsOk()) {
            VertexBufferLayout pVbl{0, 8, false};
            VertexAttribute pAttr{0, 0, VertexFormat::Float32x2, 0};
            PipelineUniformBlockMapping uboM;
            uboM.group = 0;
            uboM.binding = 3;
            uboM.bindingPoint = 0;
            uboM.visibility = ShaderStage::Fragment;
            uboM.byteSize = 16;
            uboM.aliasCount = 1;
            uboM.aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("DualParams"), false};

            // NV-5: Unmapped active sampler (`uLin` omitted from programDesc) MUST fail.
            PipelineCombinedSamplerMapping onlyNear;
            onlyNear.imageGroup = 0;
            onlyNear.imageBinding = 0;
            onlyNear.samplerGroup = 0;
            onlyNear.samplerBinding = 1;
            onlyNear.textureUnit = 0;
            onlyNear.visibility = ShaderStage::Fragment;
            onlyNear.aliasCount = 1;
            onlyNear.aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("uNear"), false};
            PipelineProgramDesc nv5Pd;
            nv5Pd.targetBackend = BackendType::WebGL2;
            nv5Pd.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
            nv5Pd.uniformBlocks = Span<const PipelineUniformBlockMapping>(&uboM, 1);
            nv5Pd.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(&onlyNear, 1);
            RenderPipelineDesc nv5Desc;
            nv5Desc.label = StringView("gl15_nv5");
            nv5Desc.layout = pl.Value();
            nv5Desc.vertexShader = vs.Value();
            nv5Desc.fragmentShader = fs.Value();
            nv5Desc.vertexLayout.buffers = Span<const VertexBufferLayout>(&pVbl, 1);
            nv5Desc.vertexLayout.attributes = Span<const VertexAttribute>(&pAttr, 1);
            nv5Desc.primitive.topology = PrimitiveTopology::TriangleStrip;
            nv5Desc.colorTargets = Span<const ColorTargetState>(&nvCt, 1);
            nv5Desc.programDesc = &nv5Pd;
            NOVA_GL_CHECK(context, device.CreateRenderPipeline(nv5Desc).IsErr());

            // NV-6: Split aliases where required VS alias is missing and optional FS alias is present MUST fail.
            PipelineCombinedSamplerMapping nv6Maps[2];
            nv6Maps[0] = onlyNear;
            nv6Maps[0].visibility = ShaderStage::Vertex | ShaderStage::Fragment;
            nv6Maps[0].aliasCount = 2;
            nv6Maps[0].aliases[0] = PipelineStageAlias{ShaderStage::Vertex, StringView("uMissingReq"), false};
            nv6Maps[0].aliases[1] = PipelineStageAlias{ShaderStage::Fragment, StringView("uNear"), true};
            nv6Maps[1].imageGroup = 0;
            nv6Maps[1].imageBinding = 0;
            nv6Maps[1].samplerGroup = 0;
            nv6Maps[1].samplerBinding = 2;
            nv6Maps[1].textureUnit = 1;
            nv6Maps[1].visibility = ShaderStage::Fragment;
            nv6Maps[1].aliasCount = 1;
            nv6Maps[1].aliases[0] = PipelineStageAlias{ShaderStage::Fragment, StringView("uLin"), false};
            PipelineProgramDesc nv6Pd = nv5Pd;
            nv6Pd.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(nv6Maps, 2);
            RenderPipelineDesc nv6Desc = nv5Desc;
            nv6Desc.label = StringView("gl15_nv6");
            nv6Desc.programDesc = &nv6Pd;
            NOVA_GL_CHECK(context, device.CreateRenderPipeline(nv6Desc).IsErr());

            // NV-7a: Duplicate alias name across 2 distinct combined samplers MUST fail.
            PipelineCombinedSamplerMapping nv7Dup[2] = {onlyNear, nv6Maps[1]};
            nv7Dup[1].aliases[0].name = StringView("uNear");
            PipelineProgramDesc nv7DupPd = nv5Pd;
            nv7DupPd.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(nv7Dup, 2);
            RenderPipelineDesc nv7DupDesc = nv5Desc;
            nv7DupDesc.label = StringView("gl15_nv7_dup");
            nv7DupDesc.programDesc = &nv7DupPd;
            NOVA_GL_CHECK(context, device.CreateRenderPipeline(nv7DupDesc).IsErr());

            // NV-7b: Non-sampler uniform (`uniform int uSpoof`) MUST NOT spoof a combined sampler!
            static constexpr char kSpoofFS[] = R"GLSL(#version 300 es
precision highp float;
layout(std140) uniform DualParams { vec4 uvAndScale; };
uniform int uSpoof;
out vec4 color;
void main() { color = vec4(float(uSpoof), uvAndScale.x, 0.0, 1.0); }
)GLSL";
            Result<ShaderModuleHandle> spoofFs =
                    device.CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment, StringView(kSpoofFS)));
            if (spoofFs.IsOk()) {
                PipelineCombinedSamplerMapping spoofMap = onlyNear;
                spoofMap.aliases[0].name = StringView("uSpoof");
                PipelineProgramDesc nv7SpoofPd = nv5Pd;
                nv7SpoofPd.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(&spoofMap, 1);
                RenderPipelineDesc nv7SpoofDesc = nv5Desc;
                nv7SpoofDesc.label = StringView("gl15_nv7_spoof");
                nv7SpoofDesc.fragmentShader = spoofFs.Value();
                nv7SpoofDesc.programDesc = &nv7SpoofPd;
                NOVA_GL_CHECK(context, device.CreateRenderPipeline(nv7SpoofDesc).IsErr());
            }
        }
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl16(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // High-bit Uint32 (16777232 vs 16777233 — indistinguishable in float32!) + VertexFormat::Unorm8x4.
    static constexpr char kIntUnormVS[] = R"GLSL(#version 300 es
layout(location = 0) in vec2 aPos;
layout(location = 1) in uint aFlags;
layout(location = 2) in vec4 aUnorm;
flat out uint vFlags;
out vec4 vUnorm;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vFlags = aFlags;
    vUnorm = aUnorm;
}
)GLSL";
    static constexpr char kIntUnormFS[] = R"GLSL(#version 300 es
precision highp float;
flat in uint vFlags;
in vec4 vUnorm;
out vec4 color;
void main() {
    float exactHighBit = (vFlags == 16777233u) ? 1.0 : 0.0;
    color = vec4(vUnorm.r, vUnorm.g, exactHighBit, vUnorm.a);
}
)GLSL";

    struct IntUnormVertex {
        float x;
        float y;
        u32 flags;
        u8 rgba[4];
    };
    const IntUnormVertex verts[6] = {
            // Left triangle: flags=16777232u (exactHighBit=0.0)
            {-1.0f, -1.0f, 16777232u, {255, 128, 64, 255}},
            { 0.0f, -1.0f, 16777232u, {255, 128, 64, 255}},
            {-1.0f,  1.0f, 16777232u, {255, 128, 64, 255}},
            // Right triangle: flags=16777233u (exactHighBit=1.0)
            { 0.0f, -1.0f, 16777233u, {255, 128, 64, 255}},
            { 1.0f, -1.0f, 16777233u, {255, 128, 64, 255}},
            { 1.0f,  1.0f, 16777233u, {255, 128, 64, 255}},
    };
    BufferDesc vbDesc = VertexBufferDesc(sizeof(verts));
    Result<BufferHandle> vb = device.CreateBuffer(vbDesc);
    NOVA_GL_CHECK(context, vb.IsOk());
    if (vb.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(vb.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(verts), sizeof(verts))).IsOk());
    }
    Result<PipelineLayoutHandle> pl = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, pl.IsOk());
    if (vb.IsErr() || pl.IsErr()) {
        return;
    }
    VertexBufferLayout vbl{0, sizeof(IntUnormVertex), false};
    VertexAttribute attrs[3] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Uint32, 8},
            {2, 0, VertexFormat::Unorm8x4, 12},
    };
    ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> pipe = MakePipeline(
            device, pl.Value(), kIntUnormVS, kIntUnormFS, &vbl, 1, attrs, 3, &ct, 1,
            Format::Undefined, CompareOp::Always, false, CullMode::None, PrimitiveTopology::TriangleList);
    NOVA_GL_CHECK(context, pipe.IsOk());
    TextureHandle target{};
    TextureViewHandle view{};
    NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, target, view));
    if (pipe.IsOk()) {
        NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, pipe.Value(), BindGroupHandle{}, false,
                                                       vb.Value(), 6, 1, view, 16, 16,
                                                       ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        static u8 pixels[16 * 16 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        PrintPixel("GL16_LEFT_INT", pixels, 12 * 16 + 2);
        PrintPixel("GL16_RIGHT_INT", pixels, 12 * 16 + 14);
        NOVA_GL_CHECK(context, PixelMatches(pixels, 12 * 16 + 2, 255, 128, 0, 255, 1));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 12 * 16 + 14, 255, 128, 255, 255, 1));
    }

    // Negative: float VertexFormat bound to integer shader input must be rejected!
    VertexAttribute badAttrs[3] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32, 8},
            {2, 0, VertexFormat::Unorm8x4, 12},
    };
    Result<RenderPipelineHandle> badPipe = MakePipeline(
            device, pl.Value(), kIntUnormVS, kIntUnormFS, &vbl, 1, badAttrs, 3, &ct, 1,
            Format::Undefined, CompareOp::Always, false, CullMode::None, PrimitiveTopology::TriangleList);
    if (badPipe.IsOk()) {
        Result<void> badDraw = DrawFullscreenAndSubmit(device, allocator, badPipe.Value(), BindGroupHandle{}, false,
                                                       vb.Value(), 6, 1, view, 16, 16,
                                                       ColorF{0.0f, 0.0f, 0.0f, 1.0f});
        NOVA_GL_CHECK(context, badDraw.IsErr() && badDraw.Code() == ErrorCode::InvalidArgument);
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CaseGl17(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // 1. Shared GL program cache: 4 PSOs from 2 VS/FS pairs -> exactly 2 GL links + 2 cache hits!
    const WebGL2ProgramStats ps0 = device.GetProgramStats();
    Result<PipelineLayoutHandle> emptyPl = MakePipelineLayout(device, nullptr, 0);
    Result<ShaderModuleHandle> vsA = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex, StringView(kFullPosVS)));
    Result<ShaderModuleHandle> fsA = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment, StringView(kRedFS)));
    Result<ShaderModuleHandle> fsB = device.CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment, StringView(kBlueFS)));
    NOVA_GL_CHECK(context, emptyPl.IsOk() && vsA.IsOk() && fsA.IsOk() && fsB.IsOk());
    if (emptyPl.IsErr() || vsA.IsErr() || fsA.IsErr() || fsB.IsErr()) {
        return;
    }
    VertexBufferLayout vbl{0, 8, false};
    VertexAttribute pa{0, 0, VertexFormat::Float32x2, 0};
    ColorTargetState ctOpaque = MakeColorTarget(Format::RGBA8Unorm, false);
    ColorTargetState ctBlend = MakeColorTarget(Format::RGBA8Unorm, true, BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha);
    auto makePso = [&](ShaderModuleHandle fs, const ColorTargetState& ct) {
        RenderPipelineDesc d;
        d.label = StringView("gl17_shared");
        d.layout = emptyPl.Value();
        d.vertexShader = vsA.Value();
        d.fragmentShader = fs;
        d.vertexLayout.buffers = Span<const VertexBufferLayout>(&vbl, 1);
        d.vertexLayout.attributes = Span<const VertexAttribute>(&pa, 1);
        d.primitive.topology = PrimitiveTopology::TriangleStrip;
        d.primitive.cullMode = CullMode::None;
        d.colorTargets = Span<const ColorTargetState>(&ct, 1);
        return device.CreateRenderPipeline(d);
    };
    Result<RenderPipelineHandle> psoA1 = makePso(fsA.Value(), ctOpaque);
    Result<RenderPipelineHandle> psoA2 = makePso(fsA.Value(), ctBlend);
    Result<RenderPipelineHandle> psoB1 = makePso(fsB.Value(), ctOpaque);
    Result<RenderPipelineHandle> psoB2 = makePso(fsB.Value(), ctBlend);
    NOVA_GL_CHECK(context, psoA1.IsOk() && psoA2.IsOk() && psoB1.IsOk() && psoB2.IsOk());
    const WebGL2ProgramStats ps1 = device.GetProgramStats();
    NOVA_GL_CHECK(context, ps1.programsLinked == ps0.programsLinked + 2u);
    NOVA_GL_CHECK(context, ps1.programCacheHits == ps0.programCacheHits + 2u);
    printf("GL17_PROGRAM_SHARE linked_delta=%llu hits_delta=%llu\n",
           static_cast<unsigned long long>(ps1.programsLinked - ps0.programsLinked),
           static_cast<unsigned long long>(ps1.programCacheHits - ps0.programCacheHits));

    // Destroy 1 sibling PSO -> live program stays alive for sibling psoA2!
    if (psoA1.IsOk() && psoA2.IsOk()) {
        NOVA_GL_CHECK(context, device.DestroyRenderPipeline(psoA1.Value()).IsOk());
        NOVA_GL_CHECK(context, device.WaitIdle().IsOk());
        NOVA_GL_CHECK(context, device.GetProgramStats().livePrograms == ps1.livePrograms);
        Result<BufferHandle> quadBuf = MakeFloatBuffer(device, kFullPosQuad, 8);
        TextureHandle t{};
        TextureViewHandle tv{};
        NOVA_GL_CHECK(context, MakeTarget(device, 4, 4, t, tv));
        if (quadBuf.IsOk()) {
            NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, psoA2.Value(), BindGroupHandle{}, false,
                                                           quadBuf.Value(), 4, 1, tv, 4, 4,
                                                           ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
            static u8 px[4 * 4 * 4];
            NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(t, 0, Span<u8>(px, sizeof(px))).IsOk());
            NOVA_GL_CHECK(context, PixelMatches(px, 5, 255, 0, 0, 255, 0));
        }
    }

    // 2. VAO/UBO/Texture caching + zero draw-time uniform binding + Force-Rebind byte-identical parity!
    u8 texData[4 * 4];
    FillSolidRGBA(texData, 2, 2, 40, 180, 220, 255);
    TextureHandle sampTex{};
    TextureViewHandle sampView{};
    NOVA_GL_CHECK(context, MakeSampledTexture(device, 2, 2, Format::RGBA8Unorm, texData, 0, sampTex, sampView));
    Result<SamplerHandle> samp = MakeNearestSampler(device);
    float uboVals[4] = {1.0f, 0.5f, 0.5f, 1.0f};
    BufferDesc uboD;
    uboD.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    uboD.memory = MemoryType::Auto;
    uboD.size = sizeof(uboVals);
    Result<BufferHandle> ubo = device.CreateBuffer(uboD);
    if (ubo.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(ubo.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(uboVals), sizeof(uboVals))).IsOk());
    }
    static constexpr char kCacheFS[] = R"GLSL(#version 300 es
precision highp float;
in vec2 vUV;
layout(std140) uniform Tint { vec4 factor; };
uniform sampler2D uTex;
out vec4 color;
void main() { color = texture(uTex, vUV) * factor; }
)GLSL";
    BindingLayoutEntry cEntries[3] = {
            {0, BindingType::UniformBuffer, ShaderStage::Fragment, 1},
            {1, BindingType::SampledTexture, ShaderStage::Fragment, 1},
            {2, BindingType::Sampler, ShaderStage::Fragment, 1},
    };
    Result<BindGroupLayoutHandle> cBgl = MakeLayout(device, 0, cEntries, 3);
    Result<PipelineLayoutHandle> cPl = cBgl.IsOk() ? MakePipelineLayout(device, &cBgl.Value(), 1)
                                                   : Result<PipelineLayoutHandle>::Failure(cBgl.GetError());
    BindGroupEntry cBgEntries[3] = {
            {0, BindGroupResource::FromBuffer(ubo.IsOk() ? ubo.Value() : BufferHandle{}, 0, sizeof(uboVals))},
            {1, BindGroupResource::FromTextureView(sampView)},
            {2, BindGroupResource::FromSampler(samp.IsOk() ? samp.Value() : SamplerHandle{})},
    };
    Result<BindGroupHandle> cBg = (cBgl.IsOk() && ubo.IsOk() && samp.IsOk())
            ? MakeBindGroup(device, cBgl.Value(), cBgEntries, 3)
            : Result<BindGroupHandle>::Failure(Error{ErrorCode::InvalidState, StringView("T"), StringView("bg"), 0});
    Result<BufferHandle> uvQuad = MakeFloatBuffer(device, kQuadUVTopLeft, 16);
    VertexBufferLayout uvVbl{0, 16, false};
    VertexAttribute uvAttrs[2] = {{0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Float32x2, 8}};
    Result<RenderPipelineHandle> cPipe = cPl.IsOk()
            ? MakePipeline(device, cPl.Value(), kFullUVVS, kCacheFS, &uvVbl, 1, uvAttrs, 2, &ctOpaque, 1)
            : Result<RenderPipelineHandle>::Failure(cPl.GetError());
    TextureHandle ctgt{};
    TextureViewHandle ctgtView{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, ctgt, ctgtView));
    if (cPipe.IsOk() && cBg.IsOk() && uvQuad.IsOk()) {
        // First draw populates cache; second draw hits VAO/UBO/Texture caches!
        NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, cPipe.Value(), cBg.Value(), true,
                                                       uvQuad.Value(), 4, 1, ctgtView, 8, 8,
                                                       ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        const WebGL2StateCacheStats st1 = device.GetStateCacheStats();
        NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, cPipe.Value(), cBg.Value(), true,
                                                       uvQuad.Value(), 4, 1, ctgtView, 8, 8,
                                                       ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        const WebGL2StateCacheStats st2 = device.GetStateCacheStats();
        NOVA_GL_CHECK(context, st2.drawTimeUniformBindings == 0u);
        NOVA_GL_CHECK(context, st2.linkTimeUniformBindings > 0u);
        NOVA_GL_CHECK(context, st2.vaoSkips > st1.vaoSkips);
        NOVA_GL_CHECK(context, st2.uboSkips > st1.uboSkips);
        NOVA_GL_CHECK(context, st2.textureSkips > st1.textureSkips);
        static u8 pixelsCached[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(ctgt, 0, Span<u8>(pixelsCached, sizeof(pixelsCached))).IsOk());

        // External GL perturbation + Force-Rebind mode must produce byte-identical pixels!
        device.SimulateExternalGlStateMutationForTest();
        device.SetForceRebind(true);
        NOVA_GL_CHECK(context, device.ForceRebindEnabled());
        const WebGL2StateCacheStats stBeforeForce = device.GetStateCacheStats();
        NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, cPipe.Value(), cBg.Value(), true,
                                                       uvQuad.Value(), 4, 1, ctgtView, 8, 8,
                                                       ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        const WebGL2StateCacheStats stAfterForce = device.GetStateCacheStats();
        device.SetForceRebind(false);
        static u8 pixelsForced[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(ctgt, 0, Span<u8>(pixelsForced, sizeof(pixelsForced))).IsOk());
        NOVA_GL_CHECK(context, memcmp(pixelsCached, pixelsForced, sizeof(pixelsCached)) == 0);
        NOVA_GL_CHECK(context, stAfterForce.vaoApplies > stBeforeForce.vaoApplies);
        NOVA_GL_CHECK(context, stAfterForce.uboApplies > stBeforeForce.uboApplies);
        NOVA_GL_CHECK(context, stAfterForce.textureApplies > stBeforeForce.textureApplies);
        NOVA_GL_CHECK(context, stAfterForce.drawTimeUniformBindings == 0u);
        printf("GL17_CACHE_PARITY vaoSkips=%llu uboSkips=%llu texSkips=%llu linkUniforms=%llu drawUniforms=%llu\n",
               static_cast<unsigned long long>(st2.vaoSkips - st1.vaoSkips),
               static_cast<unsigned long long>(st2.uboSkips - st1.uboSkips),
               static_cast<unsigned long long>(st2.textureSkips - st1.textureSkips),
               static_cast<unsigned long long>(st2.linkTimeUniformBindings),
               static_cast<unsigned long long>(st2.drawTimeUniformBindings));
    }
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

void CheckBadTailBeforeSubmit(TestContext& context, WebGL2Device& device, AllocatorContext allocator,
                              const CommandBuffer& good) {
    // Preserve the complete draw and its dependencies. Only the trailing barrier opcode is corrupt.
    alignas(kCommandRecordAlignment) static u8 bytes[2048];
    constexpr size_t lastStride = CommandRecordStride(sizeof(CommandBarriersPayload));
    const size_t size = good.Bytes().Size();
    NOVA_GL_CHECK(context, size >= lastStride && size <= sizeof(bytes));
    if (size < lastStride || size > sizeof(bytes)) {
        return;
    }
    memcpy(bytes, good.Bytes().Data(), size);
    const u16 invalidOp = 0x9999u;
    memcpy(bytes + size - lastStride, &invalidOp, sizeof(invalidOp));
    Result<CommandBuffer> bad = CommandBuffer::CreateSyntheticForTest(
            allocator, Span<const u8>(bytes, size), good.Barriers(), good.UsageSummary(),
            good.ReferencedHandles(), good.CommandCount(), good.DeviceEpoch());
    NOVA_GL_CHECK(context, bad.IsOk());
    if (bad.IsErr()) {
        return;
    }
    const WebGL2SyncStats before = device.GetSyncStats();
    const Result<SubmissionToken> rejected = device.Submit(bad.Value());
    NOVA_GL_CHECK(context, rejected.Code() == ErrorCode::InvalidArgument);
    NOVA_GL_CHECK(context, rejected.IsErr() && rejected.GetError().position == good.CommandCount());
    const WebGL2SyncStats after = device.GetSyncStats();
    NOVA_GL_CHECK(context, after.nativeDrawCalls == before.nativeDrawCalls);
    NOVA_GL_CHECK(context, after.nativeClearCalls == before.nativeClearCalls);
    NOVA_GL_CHECK(context, after.inStreamBarriersConsumed == before.inStreamBarriersConsumed);
    NOVA_GL_CHECK(context, after.fencesCreated == before.fencesCreated);
}

void CaseGl18BeginAsync(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    // 1. In-stream barriers (CommandOp::Barriers = 13) consumed cleanly.
    TextureHandle target{};
    TextureViewHandle view{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, view));
    Result<PipelineLayoutHandle> emptyPl = MakePipelineLayout(device, nullptr, 0);
    VertexBufferLayout vbl{0, 8, false};
    VertexAttribute pa{0, 0, VertexFormat::Float32x2, 0};
    ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> greenPipe = emptyPl.IsOk()
            ? MakePipeline(device, emptyPl.Value(), kFullPosVS, kGreenFS, &vbl, 1, &pa, 1, &ct, 1)
            : Result<RenderPipelineHandle>::Failure(emptyPl.GetError());
    Result<BufferHandle> quadA = MakeFloatBuffer(device, kFullPosQuad, 8);
    NOVA_GL_CHECK(context, greenPipe.IsOk() && quadA.IsOk());
    if (greenPipe.IsErr() || quadA.IsErr()) {
        return;
    }

    const u64 barriersBefore = device.GetSyncStats().inStreamBarriersConsumed;
    Result<CommandEncoder> encRes = MakeEncoder(device, allocator, "gl18_barriers");
    NOVA_GL_CHECK(context, encRes.IsOk());
    if (encRes.IsOk()) {
        CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
        Barrier b0;
        b0.kind = ResourceKind::Texture;
        b0.handle = target.value;
        b0.srcStageMask = PipelineStage::TopOfPipe;
        b0.dstStageMask = PipelineStage::ColorAttachmentOutput;
        b0.dstAccessMask = AccessFlags::ColorAttachmentWrite;
        b0.oldLayout = ResourceLayout::Undefined;
        b0.newLayout = ResourceLayout::ColorAttachment;
        Barrier b1;
        b1.kind = ResourceKind::Texture;
        b1.handle = target.value;
        b1.srcStageMask = b0.dstStageMask;
        b1.srcAccessMask = b0.dstAccessMask;
        b1.dstStageMask = PipelineStage::FragmentShader;
        b1.dstAccessMask = AccessFlags::SampledTextureRead;
        b1.oldLayout = b0.newLayout;
        b1.newLayout = ResourceLayout::ShaderReadOnly;
        RenderPassColorAttachment ca;
        ca.view = view;
        ca.loadOp = LoadOp::Clear;
        ca.storeOp = StoreOp::Store;
        ca.clearValue = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
        Result<void> s = enc.RecordBarriers(Span<const Barrier>(&b0, 1));
        if (s.IsOk()) s = enc.BeginRenderPass(pass);
        if (s.IsOk()) s = enc.SetPipeline(greenPipe.Value());
        if (s.IsOk()) s = enc.SetVertexBuffer(0, quadA.Value(), 0);
        if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
        if (s.IsOk()) s = enc.EndRenderPass();
        Barrier between = b0;
        between.oldLayout = b0.newLayout;
        between.srcStageMask = b0.dstStageMask;
        between.srcAccessMask = b0.dstAccessMask;
        if (s.IsOk()) s = enc.RecordBarriers(Span<const Barrier>(&between, 1));
        if (s.IsOk()) s = enc.BeginRenderPass(pass);
        if (s.IsOk()) s = enc.SetPipeline(greenPipe.Value());
        if (s.IsOk()) s = enc.SetVertexBuffer(0, quadA.Value(), 0);
        if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
        if (s.IsOk()) s = enc.EndRenderPass();
        if (s.IsOk()) s = enc.RecordBarriers(Span<const Barrier>(&b1, 1));
        NOVA_GL_CHECK(context, s.IsOk());
        if (s.IsOk()) {
            Result<CommandBuffer> finished = enc.Finish();
            NOVA_GL_CHECK(context, finished.IsOk());
            if (finished.IsOk()) {
                CheckBadTailBeforeSubmit(context, device, allocator, finished.Value());
                NOVA_GL_CHECK(context, device.Submit(finished.Value()).IsOk());
            }
        }
    }
    NOVA_GL_CHECK(context, device.GetSyncStats().inStreamBarriersConsumed == barriersBefore + 3u);

    // 2. Independent malformed first-command case.
    {
        const u64 drawsBeforeBad = device.GetSyncStats().nativeDrawCalls;
        u8 badBytes[64] = {};
        CommandRecordHeader hdr{};
        hdr.op = 0x9999u;
        hdr.flags = 0;
        hdr.payloadSize = 0;
        memcpy(badBytes, &hdr, sizeof(hdr));
        Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                allocator, Span<const u8>(badBytes, sizeof(badBytes)), {}, {}, {}, 1u, device.GetEpoch());
        NOVA_GL_CHECK(context, synth.IsOk());
        if (synth.IsOk()) {
            Result<SubmissionToken> badSub = device.Submit(synth.Value());
            NOVA_GL_CHECK(context, badSub.IsErr());
            NOVA_GL_CHECK(context, device.GetSyncStats().nativeDrawCalls == drawsBeforeBad);
        }
    }

    // 3. Deferred deletion backendId slot-reuse isolation + REAL cross-event-loop fence polling!
    // Force 2 non-blocking Poll() timeouts first, destroy quadA while in-flight, allocate quadB
    // (reusing slot!), submit quadB WITHOUT WaitIdle, and let the browser event loop poll fence!
    NOVA_GL_CHECK(context, device.WaitIdle().IsOk());
    Result<BufferHandle> bufA = MakeFloatBuffer(device, kFullPosQuad, 8);
    NOVA_GL_CHECK(context, bufA.IsOk());
    if (bufA.IsErr()) {
        return;
    }
    device.SimulateNextFenceTimeoutsForTest(2u);
    NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, greenPipe.Value(), BindGroupHandle{}, false,
                                                   bufA.Value(), 4, 1, view, 8, 8,
                                                   ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
    const u64 timeoutsBefore = device.GetSyncStats().fenceTimeouts;
    NOVA_GL_CHECK(context, device.GetSyncStats().inFlightBatches >= 1u);

    // Destroy bufA while in-flight -> detached to retired bucket by backendId.
    NOVA_GL_CHECK(context, device.DestroyBuffer(bufA.Value()).IsOk());
    // Immediately create bufB (slot reuse!).
    Result<BufferHandle> bufB = MakeFloatBuffer(device, kFullPosQuad, 8);
    NOVA_GL_CHECK(context, bufB.IsOk());
    if (bufB.IsErr()) {
        return;
    }
    NOVA_GL_CHECK(context, bufB.Value().Index() == bufA.Value().Index());
    NOVA_GL_CHECK(context, bufB.Value().Generation() != bufA.Value().Generation());
    NOVA_GL_CHECK(context, device.GetBufferDesc(bufA.Value()).IsErr());
    // Two non-blocking polls hit forced timeouts (zero busy-wait).
    device.Poll();
    device.Poll();
    NOVA_GL_CHECK(context, device.GetSyncStats().fenceTimeouts >= timeoutsBefore + 2u);
    NOVA_GL_CHECK(context, device.GetSyncStats().inFlightBatches >= 1u);

    g_state.gl18LiveBufferB = bufB.Value();
    g_state.gl18Pipeline = greenPipe.Value();
    g_state.gl18Target = target;
    g_state.gl18TargetView = view;
    g_state.gl18PollTicks = 0;
}

void CaseGl18FinishAsync(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();
    // Fence must have completed across browser event-loop ticks WITHOUT WaitIdle!
    NOVA_GL_CHECK(context, device.GetSyncStats().inFlightBatches == 0u);
    NOVA_GL_CHECK(context, device.GetSyncStats().fencesSignaled > 0u);
    printf("GL18_ASYNC_FENCE pollTicks=%u inFlight=%llu signaled=%llu\n",
           static_cast<unsigned>(g_state.gl18PollTicks),
           static_cast<unsigned long long>(device.GetSyncStats().inFlightBatches),
           static_cast<unsigned long long>(device.GetSyncStats().fencesSignaled));
#if defined(__EMSCRIPTEN__)
    // A warm submission uses a real WebGLSync, but must not append an
    // Emscripten GL.syncs slot. Some SDKs elide the unused table entirely.
    const int syncSlots = EM_ASM_INT({ return GL.syncs ? GL.syncs.length : 0; });
    // Measure only a warm draw using the cached framebuffer. Readback and the
    // explicit diagnostic query below must not count as submission work.
    EM_ASM({
        const proto = WebGL2RenderingContext.prototype;
        Module['savedGetError'] = proto.getError;
        Module['submitErrorPolls'] = 0;
        proto.getError = function() {
            ++Module['submitErrorPolls'];
            return Module['savedGetError'].call(this);
        };
    });
#endif
    // Now bufA's deferred GL delete has executed; bufB (reused slot) MUST still be intact and drawable!
    NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(device, allocator, g_state.gl18Pipeline, BindGroupHandle{}, false,
                                                   g_state.gl18LiveBufferB, 4, 1, g_state.gl18TargetView, 8, 8,
                                                   ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
#if defined(__EMSCRIPTEN__)
    const int polls = EM_ASM_INT({
        WebGL2RenderingContext.prototype.getError = Module['savedGetError'];
        delete Module['savedGetError'];
        return Module['submitErrorPolls'];
    });
    // GL18 uses Development fault injection. The Shipping counterpart is the
    // warm submission check in tests/wasm_budget_2d/chrome_verify.mjs.
    NOVA_GL_CHECK(context, polls > 0);
    NOVA_GL_CHECK(context, EM_ASM_INT({ return GL.syncs ? GL.syncs.length : 0; }) == syncSlots);
#endif
    static u8 px[8 * 8 * 4];
    NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(g_state.gl18Target, 0, Span<u8>(px, sizeof(px))).IsOk());
    NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 255, 0, 255, 0));
    NOVA_GL_CHECK(context, device.PollGlError() == 0);
}

// ---------------------------------------------------------------------------
// Round 6 WebGL2 Command Validation & State Cache Coherence Cases (GL-19..GL-22)
// ---------------------------------------------------------------------------

void CaseGl19(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    TextureHandle target{};
    TextureViewHandle view{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, view));
    Result<BufferHandle> quadBuf = MakeFloatBuffer(device, kFullPosQuad, 8);
    Result<PipelineLayoutHandle> emptyPl = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, quadBuf.IsOk() && emptyPl.IsOk());
    if (quadBuf.IsErr() || emptyPl.IsErr()) {
        return;
    }
    VertexBufferLayout vbl{0, 8, false};
    VertexAttribute pa{0, 0, VertexFormat::Float32x2, 0};
    ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> redPipe = MakePipeline(
            device, emptyPl.Value(), kFullPosVS, kRedFS, &vbl, 1, &pa, 1, &ct, 1);
    NOVA_GL_CHECK(context, redPipe.IsOk());
    if (redPipe.IsErr()) {
        return;
    }

    BufferDesc idxDesc;
    idxDesc.usage = BufferUsage::Index | BufferUsage::CopyDst;
    idxDesc.memory = MemoryType::Auto;
    idxDesc.size = 16;
    Result<BufferHandle> idxBuf = device.CreateBuffer(idxDesc);
    NOVA_GL_CHECK(context, idxBuf.IsOk());
    const u16 idxData[6] = {0, 1, 2, 2, 1, 3};
    if (idxBuf.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(idxBuf.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(idxData), sizeof(idxData)))
                                           .IsOk());
    }

    // 1. Zero-count Draw / DrawIndexed must succeed with zero native draws, zero state-cache
    //    applies for draw state, and untouched clear pixels.
    {
        const WebGL2SyncStats syncBefore = device.GetSyncStats();
        const WebGL2StateCacheStats cacheBefore = device.GetStateCacheStats();
        Result<CommandEncoder> encRes =
                BeginColorPass(device, allocator, view, 8, 8, ColorF{0.0f, 0.0f, 1.0f, 1.0f});
        NOVA_GL_CHECK(context, encRes.IsOk());
        if (encRes.IsOk()) {
            CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
            Result<void> s = enc.SetPipeline(redPipe.Value());
            if (s.IsOk()) s = enc.SetVertexBuffer(0, quadBuf.Value(), 0);
            if (s.IsOk() && idxBuf.IsOk()) s = enc.SetIndexBuffer(idxBuf.Value(), IndexFormat::Uint16, 0);
            if (s.IsOk()) s = enc.Draw(0, 1, 0, 0);
            if (s.IsOk()) s = enc.Draw(4, 0, 0, 0);
            if (s.IsOk() && idxBuf.IsOk()) s = enc.DrawIndexed(0, 1, 0, 0, 0);
            if (s.IsOk() && idxBuf.IsOk()) s = enc.DrawIndexed(6, 0, 0, 0, 0);
            if (s.IsOk()) s = enc.EndRenderPass();
            NOVA_GL_CHECK(context, s.IsOk());
            if (s.IsOk()) {
                NOVA_GL_CHECK(context, FinishAndSubmit(device, enc).IsOk());
            }
        }
        const WebGL2SyncStats syncAfter = device.GetSyncStats();
        const WebGL2StateCacheStats cacheAfter = device.GetStateCacheStats();
        NOVA_GL_CHECK(context, syncAfter.nativeDrawCalls == syncBefore.nativeDrawCalls);
        NOVA_GL_CHECK(context, cacheAfter.programApplies == cacheBefore.programApplies);
        NOVA_GL_CHECK(context, cacheAfter.vaoApplies == cacheBefore.vaoApplies);
        static u8 px[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(px, sizeof(px))).IsOk());
        NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 2. Synthetic CommandOp::Draw with non-zero firstInstance must be rejected (UnsupportedPlatform).
    {
        CommandStream stream;
        NOVA_GL_CHECK(context, stream.Initialize(allocator, 2048, 32).IsOk());
        CommandBeginRenderPassPayload bp{};
        bp.colorCount = 1u;
        bp.colorAttachments[0].view = view;
        bp.colorAttachments[0].loadOp = LoadOp::Clear;
        bp.colorAttachments[0].storeOp = StoreOp::Store;
        bp.colorAttachments[0].clearValue = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
        CommandSetPipelinePayload sp{redPipe.Value()};
        CommandSetVertexBufferPayload svb{0u, 0u, quadBuf.Value(), 0u};
        CommandDrawPayload dp{4u, 1u, 0u, 1u}; // firstInstance = 1
        CommandEndRenderPassPayload ep{1u};
        NOVA_GL_CHECK(context, stream.Append(CommandOp::BeginRenderPass, &bp, sizeof(bp)).IsOk());
        NOVA_GL_CHECK(context, stream.Append(CommandOp::SetPipeline, &sp, sizeof(sp)).IsOk());
        NOVA_GL_CHECK(context, stream.Append(CommandOp::SetVertexBuffer, &svb, sizeof(svb)).IsOk());
        NOVA_GL_CHECK(context, stream.Append(CommandOp::Draw, &dp, sizeof(dp)).IsOk());
        NOVA_GL_CHECK(context, stream.Append(CommandOp::EndRenderPass, &ep, sizeof(ep)).IsOk());
        CommandReference refs[3] = {
                {ResourceKind::TextureView, view.value},
                {ResourceKind::RenderPipeline, redPipe.Value().value},
                {ResourceKind::Buffer, quadBuf.Value().value},
        };
        Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                allocator, stream.Bytes(), {}, {}, Span<const CommandReference>(refs, 3), stream.CommandCount(),
                device.GetEpoch());
        NOVA_GL_CHECK(context, synth.IsOk());
        if (synth.IsOk()) {
            const u64 drawsBefore = device.GetSyncStats().nativeDrawCalls;
            const Result<SubmissionToken> res = device.Submit(synth.Value());
            NOVA_GL_CHECK(context, res.IsErr() && res.Code() == ErrorCode::UnsupportedPlatform);
            NOVA_GL_CHECK(context, device.GetSyncStats().nativeDrawCalls == drawsBefore);
        }
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 3. CopyBufferToBuffer: zero-size, overlapping self-copy, OOB copy rejected; non-overlapping self-copy succeeds.
    BufferDesc copyDesc;
    copyDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    copyDesc.memory = MemoryType::Auto;
    copyDesc.size = 64;
    Result<BufferHandle> copyBuf = device.CreateBuffer(copyDesc);
    NOVA_GL_CHECK(context, copyBuf.IsOk());
    if (copyBuf.IsOk()) {
        u8 pattern[64];
        for (u32 i = 0; i < 64u; ++i) {
            pattern[i] = static_cast<u8>(0x20u + i);
        }
        NOVA_GL_CHECK(context, device.WriteBuffer(copyBuf.Value(), 0, Span<const u8>(pattern, sizeof(pattern))).IsOk());

        // Overlapping self-copy through real CommandEncoder (previously triggered GL_INVALID_VALUE!).
        {
            const u64 copiesBefore = device.GetSyncStats().nativeCopyCalls;
            Result<CommandEncoder> encRes = MakeEncoder(device, allocator, "gl19_overlap_copy");
            NOVA_GL_CHECK(context, encRes.IsOk());
            if (encRes.IsOk()) {
                CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
                Result<void> s = enc.CopyBufferToBuffer(copyBuf.Value(), 0, copyBuf.Value(), 8, 16);
                Result<void> sub = s.IsOk() ? FinishAndSubmit(device, enc) : s;
                NOVA_GL_CHECK(context, sub.IsErr() && sub.Code() == ErrorCode::InvalidArgument);
                NOVA_GL_CHECK(context, device.GetSyncStats().nativeCopyCalls == copiesBefore);
            }
            NOVA_GL_CHECK(context, device.PollGlError() == 0);
        }

        // Synthetic zero-size copy and OOB copy rejected.
        auto submitSyntheticCopy = [&](u64 srcOff, u64 dstOff, u64 sz) -> Result<SubmissionToken> {
            CommandStream stream;
            if (stream.Initialize(allocator, 512, 8).IsErr()) {
                return Result<SubmissionToken>::Failure(Error{ErrorCode::OutOfMemory, StringView("T"), StringView("init"), 0});
            }
            CommandCopyBufferToBufferPayload cp{copyBuf.Value(), copyBuf.Value(), srcOff, dstOff, sz};
            if (stream.Append(CommandOp::CopyBufferToBuffer, &cp, sizeof(cp)).IsErr()) {
                return Result<SubmissionToken>::Failure(Error{ErrorCode::InternalError, StringView("T"), StringView("app"), 0});
            }
            CommandReference ref{ResourceKind::Buffer, copyBuf.Value().value};
            Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                    allocator, stream.Bytes(), {}, {}, Span<const CommandReference>(&ref, 1), stream.CommandCount(),
                    device.GetEpoch());
            if (synth.IsErr()) {
                return Result<SubmissionToken>::Failure(synth.GetError());
            }
            return device.Submit(synth.Value());
        };
        const u64 copiesBeforeBad = device.GetSyncStats().nativeCopyCalls;
        const Result<SubmissionToken> zeroCopy = submitSyntheticCopy(0, 16, 0);
        NOVA_GL_CHECK(context, zeroCopy.IsErr() && zeroCopy.Code() == ErrorCode::InvalidArgument);
        const Result<SubmissionToken> oobSrcCopy = submitSyntheticCopy(56, 0, 16);
        NOVA_GL_CHECK(context, oobSrcCopy.IsErr() && oobSrcCopy.Code() == ErrorCode::InvalidArgument);
        const Result<SubmissionToken> oobDstCopy = submitSyntheticCopy(0, 56, 16);
        NOVA_GL_CHECK(context, oobDstCopy.IsErr() && oobDstCopy.Code() == ErrorCode::InvalidArgument);
        NOVA_GL_CHECK(context, device.GetSyncStats().nativeCopyCalls == copiesBeforeBad);
        NOVA_GL_CHECK(context, device.PollGlError() == 0);

        // Non-overlapping self-copy [0, 16) -> [32, 48) succeeds cleanly and copies exact bytes.
        {
            Result<CommandEncoder> encRes = MakeEncoder(device, allocator, "gl19_disjoint_copy");
            NOVA_GL_CHECK(context, encRes.IsOk());
            if (encRes.IsOk()) {
                CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
                Result<void> s = enc.CopyBufferToBuffer(copyBuf.Value(), 0, copyBuf.Value(), 32, 16);
                NOVA_GL_CHECK(context, s.IsOk());
                if (s.IsOk()) {
                    NOVA_GL_CHECK(context, FinishAndSubmit(device, enc).IsOk());
                }
            }
            u8 readBack[64] = {};
            NOVA_GL_CHECK(context, device.ReadBufferRange(copyBuf.Value(), 0, 64, Span<u8>(readBack, 64)).IsOk());
            NOVA_GL_CHECK(context, memcmp(readBack + 32, pattern, 16) == 0);
            NOVA_GL_CHECK(context, device.PollGlError() == 0);
        }
    }
}

void CaseGl20(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    TextureHandle target{};
    TextureViewHandle view{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, target, view));
    Result<BufferHandle> quadBuf = MakeFloatBuffer(device, kFullPosQuad, 8);
    Result<PipelineLayoutHandle> emptyPl = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, quadBuf.IsOk() && emptyPl.IsOk());
    if (quadBuf.IsErr() || emptyPl.IsErr()) {
        return;
    }
    VertexBufferLayout vbl{0, 8, false};
    VertexAttribute pa{0, 0, VertexFormat::Float32x2, 0};
    ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> greenPipe = MakePipeline(
            device, emptyPl.Value(), kFullPosVS, kGreenFS, &vbl, 1, &pa, 1, &ct, 1);
    NOVA_GL_CHECK(context, greenPipe.IsOk());
    if (greenPipe.IsErr()) {
        return;
    }

    // 1. OOB vertex range, GLsizei overflow, misaligned vertex offset, non-index buffer bound as index buffer.
    auto submitSyntheticDraw = [&](u64 vbOffset, u32 vertexCount, u32 instanceCount, u32 firstVertex,
                                   bool indexed, BufferHandle indexHandle, IndexFormat idxFmt, u64 idxOffset,
                                   u32 indexCount, u32 firstIndex) -> Result<SubmissionToken> {
        CommandStream stream;
        if (stream.Initialize(allocator, 2048, 32).IsErr()) {
            return Result<SubmissionToken>::Failure(Error{ErrorCode::OutOfMemory, StringView("T"), StringView("init"), 0});
        }
        CommandBeginRenderPassPayload bp{};
        bp.colorCount = 1u;
        bp.colorAttachments[0].view = view;
        bp.colorAttachments[0].loadOp = LoadOp::Clear;
        bp.colorAttachments[0].storeOp = StoreOp::Store;
        bp.colorAttachments[0].clearValue = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
        CommandSetPipelinePayload sp{greenPipe.Value()};
        CommandSetVertexBufferPayload svb{0u, 0u, quadBuf.Value(), vbOffset};
        CommandEndRenderPassPayload ep{1u};
        (void)stream.Append(CommandOp::BeginRenderPass, &bp, sizeof(bp));
        (void)stream.Append(CommandOp::SetPipeline, &sp, sizeof(sp));
        (void)stream.Append(CommandOp::SetVertexBuffer, &svb, sizeof(svb));
        CommandReference refs[4] = {
                {ResourceKind::TextureView, view.value},
                {ResourceKind::RenderPipeline, greenPipe.Value().value},
                {ResourceKind::Buffer, quadBuf.Value().value},
                {ResourceKind::Buffer, indexHandle.value},
        };
        u32 refCount = 3u;
        if (indexed) {
            CommandSetIndexBufferPayload sib{};
            sib.buffer = indexHandle;
            sib.offset = idxOffset;
            sib.format = idxFmt;
            (void)stream.Append(CommandOp::SetIndexBuffer, &sib, sizeof(sib));
            CommandDrawIndexedPayload dip{indexCount, instanceCount, firstIndex, 0, 0u};
            (void)stream.Append(CommandOp::DrawIndexed, &dip, sizeof(dip));
            refCount = 4u;
        } else {
            CommandDrawPayload dp{vertexCount, instanceCount, firstVertex, 0u};
            (void)stream.Append(CommandOp::Draw, &dp, sizeof(dp));
        }
        (void)stream.Append(CommandOp::EndRenderPass, &ep, sizeof(ep));
        Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                allocator, stream.Bytes(), {}, {}, Span<const CommandReference>(refs, refCount),
                stream.CommandCount(), device.GetEpoch());
        if (synth.IsErr()) {
            return Result<SubmissionToken>::Failure(synth.GetError());
        }
        return device.Submit(synth.Value());
    };

    BufferDesc idxDesc;
    idxDesc.usage = BufferUsage::Index | BufferUsage::CopyDst;
    idxDesc.memory = MemoryType::Auto;
    idxDesc.size = 32;
    Result<BufferHandle> idxBuf = device.CreateBuffer(idxDesc);
    NOVA_GL_CHECK(context, idxBuf.IsOk());
    const u32 idx32[6] = {0, 1, 2, 2, 1, 3};
    if (idxBuf.IsOk()) {
        NOVA_GL_CHECK(context, device.WriteBuffer(idxBuf.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(idx32), sizeof(idx32)))
                                           .IsOk());
    }

    const u64 drawsBeforeOob = device.GetSyncStats().nativeDrawCalls;
    // quadBuf has 32 bytes (4 vertices * 8 bytes): vertexCount=5 is OOB!
    const Result<SubmissionToken> oobVertCount =
            submitSyntheticDraw(0, 5, 1, 0, false, BufferHandle{}, IndexFormat::Uint16, 0, 0, 0);
    NOVA_GL_CHECK(context, oobVertCount.IsErr() && oobVertCount.Code() == ErrorCode::InvalidArgument);
    // firstVertex=2, vertexCount=3 -> 5 vertices > 4!
    const Result<SubmissionToken> oobFirstVert =
            submitSyntheticDraw(0, 3, 1, 2, false, BufferHandle{}, IndexFormat::Uint16, 0, 0, 0);
    NOVA_GL_CHECK(context, oobFirstVert.IsErr() && oobFirstVert.Code() == ErrorCode::InvalidArgument);
    // GLsizei overflow (> INT32_MAX).
    const Result<SubmissionToken> overflowVerts =
            submitSyntheticDraw(0, 0x80000001u, 1, 0, false, BufferHandle{}, IndexFormat::Uint16, 0, 0, 0);
    NOVA_GL_CHECK(context, overflowVerts.IsErr() && overflowVerts.Code() == ErrorCode::OutOfCapacity);
    // Misaligned vertex buffer offset (2 bytes).
    const Result<SubmissionToken> misalignedVb =
            submitSyntheticDraw(2, 3, 1, 0, false, BufferHandle{}, IndexFormat::Uint16, 0, 0, 0);
    NOVA_GL_CHECK(context, misalignedVb.IsErr() && misalignedVb.Code() == ErrorCode::InvalidAlignment);
    // Non-index buffer bound as index buffer.
    const Result<SubmissionToken> nonIdxAsIdx =
            submitSyntheticDraw(0, 0, 1, 0, true, quadBuf.Value(), IndexFormat::Uint16, 0, 3, 0);
    NOVA_GL_CHECK(context, nonIdxAsIdx.IsErr() && nonIdxAsIdx.Code() == ErrorCode::InvalidArgument);
    if (idxBuf.IsOk()) {
        // Misaligned Uint32 index offset (2 bytes).
        const Result<SubmissionToken> misalignedIdx =
                submitSyntheticDraw(0, 0, 1, 0, true, idxBuf.Value(), IndexFormat::Uint32, 2, 3, 0);
        NOVA_GL_CHECK(context, misalignedIdx.IsErr() && misalignedIdx.Code() == ErrorCode::InvalidAlignment);
        // OOB index range (offset 16 + firstIndex 2 * 4 + indexCount 3 * 4 = 36 > 32).
        const Result<SubmissionToken> oobIdx =
                submitSyntheticDraw(0, 0, 1, 0, true, idxBuf.Value(), IndexFormat::Uint32, 16, 3, 2);
        NOVA_GL_CHECK(context, oobIdx.IsErr() && oobIdx.Code() == ErrorCode::InvalidArgument);
    }
    NOVA_GL_CHECK(context, device.GetSyncStats().nativeDrawCalls == drawsBeforeOob);
    NOVA_GL_CHECK(context, device.PollGlError() == 0);

    // 2. Valid DrawIndexed with Uint32 + offset renders exact green pixels.
    if (idxBuf.IsOk()) {
        Result<CommandEncoder> encRes =
                BeginColorPass(device, allocator, view, 8, 8, ColorF{0.0f, 0.0f, 0.0f, 1.0f});
        NOVA_GL_CHECK(context, encRes.IsOk());
        if (encRes.IsOk()) {
            CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
            Result<void> s = enc.SetPipeline(greenPipe.Value());
            if (s.IsOk()) s = enc.SetVertexBuffer(0, quadBuf.Value(), 0);
            if (s.IsOk()) s = enc.SetIndexBuffer(idxBuf.Value(), IndexFormat::Uint32, 0);
            if (s.IsOk()) s = enc.DrawIndexed(6, 1, 0, 0, 0);
            if (s.IsOk()) s = enc.EndRenderPass();
            NOVA_GL_CHECK(context, s.IsOk());
            if (s.IsOk()) {
                NOVA_GL_CHECK(context, FinishAndSubmit(device, enc).IsOk());
            }
        }
        static u8 px[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(px, sizeof(px))).IsOk());
        NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 3. UBO alignment boundary (GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT) + compatible bind-group
    //    persistence across SetPipeline + bind-group layout mismatch rejection!
    static constexpr char kUboColorFS[] = R"GLSL(#version 300 es
precision highp float;
layout(std140) uniform Tint { vec4 c; };
out vec4 color;
void main() { color = c; }
)GLSL";
    static constexpr char kUboColorHalfFS[] = R"GLSL(#version 300 es
precision highp float;
layout(std140) uniform Tint { vec4 c; };
out vec4 color;
void main() { color = vec4(c.rgb * 0.5, 1.0); }
)GLSL";
    const u32 uboAlign = static_cast<u32>(device.GetContextInfo().uniformBufferOffsetAlignment);
    const u32 strideBytes = uboAlign >= 64u ? uboAlign : 64u;
    BufferDesc uboDesc;
    uboDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    uboDesc.memory = MemoryType::Auto;
    uboDesc.size = static_cast<u64>(strideBytes) * 2u;
    Result<BufferHandle> uboBuf = device.CreateBuffer(uboDesc);
    NOVA_GL_CHECK(context, uboBuf.IsOk());
    if (uboBuf.IsOk()) {
        const float c0[4] = {1.0f, 0.0f, 0.0f, 1.0f};
        const float c1[4] = {0.0f, 1.0f, 0.5f, 1.0f};
        NOVA_GL_CHECK(context, device.WriteBuffer(uboBuf.Value(), 0,
                                                  Span<const u8>(reinterpret_cast<const u8*>(c0), sizeof(c0))).IsOk());
        NOVA_GL_CHECK(context, device.WriteBuffer(uboBuf.Value(), strideBytes,
                                                  Span<const u8>(reinterpret_cast<const u8*>(c1), sizeof(c1))).IsOk());
    }
    BindingLayoutEntry uboEntry{0, BindingType::UniformBuffer, ShaderStage::Fragment, 1};
    Result<BindGroupLayoutHandle> bglA = MakeLayout(device, 0, &uboEntry, 1);
    BindingLayoutEntry otherEntry{1, BindingType::UniformBuffer, ShaderStage::Fragment, 1};
    Result<BindGroupLayoutHandle> bglB = MakeLayout(device, 0, &otherEntry, 1);
    Result<PipelineLayoutHandle> plA = bglA.IsOk() ? MakePipelineLayout(device, &bglA.Value(), 1)
                                                   : Result<PipelineLayoutHandle>::Failure(bglA.GetError());
    Result<RenderPipelineHandle> uboPipe1 = plA.IsOk()
            ? MakePipeline(device, plA.Value(), kFullPosVS, kUboColorFS, &vbl, 1, &pa, 1, &ct, 1)
            : Result<RenderPipelineHandle>::Failure(plA.GetError());
    Result<RenderPipelineHandle> uboPipe2 = plA.IsOk()
            ? MakePipeline(device, plA.Value(), kFullPosVS, kUboColorHalfFS, &vbl, 1, &pa, 1, &ct, 1)
            : Result<RenderPipelineHandle>::Failure(plA.GetError());

    if (uboBuf.IsOk() && bglA.IsOk() && bglB.IsOk() && uboPipe1.IsOk() && uboPipe2.IsOk()) {
        // Non-zero aligned UBO offset = strideBytes renders c1 = (0, 255, 128, 255).
        BindGroupEntry alignedEntry{0, BindGroupResource::FromBuffer(uboBuf.Value(), strideBytes, 16u)};
        Result<BindGroupHandle> alignedBg = MakeBindGroup(device, bglA.Value(), &alignedEntry, 1);
        NOVA_GL_CHECK(context, alignedBg.IsOk());
        // Compatible bind group bound ONCE before SetPipeline(uboPipe1) and reused across SetPipeline(uboPipe2)!
        if (alignedBg.IsOk()) {
            Result<CommandEncoder> encRes =
                    BeginColorPass(device, allocator, view, 8, 8, ColorF{0.0f, 0.0f, 0.0f, 1.0f});
            NOVA_GL_CHECK(context, encRes.IsOk());
            if (encRes.IsOk()) {
                CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
                Result<void> s = enc.SetBindGroup(0, alignedBg.Value());
                if (s.IsOk()) s = enc.SetVertexBuffer(0, quadBuf.Value(), 0);
                if (s.IsOk()) s = enc.SetPipeline(uboPipe1.Value());
                if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
                if (s.IsOk()) s = enc.SetPipeline(uboPipe2.Value());
                if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
                if (s.IsOk()) s = enc.EndRenderPass();
                NOVA_GL_CHECK(context, s.IsOk());
                if (s.IsOk()) {
                    NOVA_GL_CHECK(context, FinishAndSubmit(device, enc).IsOk());
                }
            }
            static u8 px[8 * 8 * 4];
            NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(px, sizeof(px))).IsOk());
            NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 128, 64, 255, 2));
            NOVA_GL_CHECK(context, device.PollGlError() == 0);
        }

        // Wrong bind-group layout (bglB instead of bglA) rejected via synthetic CB with InvalidState.
        BindGroupEntry wrongLayoutEntry{1, BindGroupResource::FromBuffer(uboBuf.Value(), 0, 16u)};
        Result<BindGroupHandle> wrongBg = MakeBindGroup(device, bglB.Value(), &wrongLayoutEntry, 1);
        NOVA_GL_CHECK(context, wrongBg.IsOk());
        if (wrongBg.IsOk()) {
            CommandStream stream;
            NOVA_GL_CHECK(context, stream.Initialize(allocator, 2048, 32).IsOk());
            CommandBeginRenderPassPayload bp{};
            bp.colorCount = 1u;
            bp.colorAttachments[0].view = view;
            bp.colorAttachments[0].loadOp = LoadOp::Clear;
            bp.colorAttachments[0].storeOp = StoreOp::Store;
            CommandSetPipelinePayload sp{uboPipe1.Value()};
            CommandSetBindGroupPayload sbg{0u, 0u, wrongBg.Value(), {}};
            CommandSetVertexBufferPayload svb{0u, 0u, quadBuf.Value(), 0u};
            CommandDrawPayload dp{4u, 1u, 0u, 0u};
            CommandEndRenderPassPayload ep{1u};
            (void)stream.Append(CommandOp::BeginRenderPass, &bp, sizeof(bp));
            (void)stream.Append(CommandOp::SetPipeline, &sp, sizeof(sp));
            (void)stream.Append(CommandOp::SetBindGroup, &sbg, sizeof(sbg));
            (void)stream.Append(CommandOp::SetVertexBuffer, &svb, sizeof(svb));
            (void)stream.Append(CommandOp::Draw, &dp, sizeof(dp));
            (void)stream.Append(CommandOp::EndRenderPass, &ep, sizeof(ep));
            CommandReference refs[4] = {
                    {ResourceKind::TextureView, view.value},
                    {ResourceKind::RenderPipeline, uboPipe1.Value().value},
                    {ResourceKind::BindGroup, wrongBg.Value().value},
                    {ResourceKind::Buffer, quadBuf.Value().value},
            };
            Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                    allocator, stream.Bytes(), {}, {}, Span<const CommandReference>(refs, 4),
                    stream.CommandCount(), device.GetEpoch());
            NOVA_GL_CHECK(context, synth.IsOk());
            if (synth.IsOk()) {
                const u64 drawsBefore = device.GetSyncStats().nativeDrawCalls;
                const Result<SubmissionToken> badLayoutSub = device.Submit(synth.Value());
                NOVA_GL_CHECK(context, badLayoutSub.IsErr() && badLayoutSub.Code() == ErrorCode::InvalidState);
                NOVA_GL_CHECK(context, device.GetSyncStats().nativeDrawCalls == drawsBefore);
            }
            NOVA_GL_CHECK(context, device.PollGlError() == 0);
        }

        // Zero-size UBO binding rejected cleanly (size == 0 must not reach glBindBufferRange).
        BindGroupEntry zeroUboEntry{0, BindGroupResource::FromBuffer(uboBuf.Value(), 0, 0u)};
        Result<BindGroupHandle> zeroBg = MakeBindGroup(device, bglA.Value(), &zeroUboEntry, 1);
        if (zeroBg.IsOk()) {
            const Result<void> zeroDraw = DrawFullscreenAndSubmit(
                    device, allocator, uboPipe1.Value(), zeroBg.Value(), true, quadBuf.Value(), 4, 1, view, 8, 8,
                    ColorF{0.0f, 0.0f, 0.0f, 1.0f});
            NOVA_GL_CHECK(context, zeroDraw.IsErr());
        } else {
            NOVA_GL_CHECK(context, zeroBg.IsErr());
        }
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 4. Texture-FBO feedback loop: sampling the active color attachment in the same pass rejected cleanly!
    {
        Result<SamplerHandle> samp = MakeNearestSampler(device);
        BindingLayoutEntry texEntries[2] = {
                {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {1, BindingType::Sampler, ShaderStage::Fragment, 1},
        };
        Result<BindGroupLayoutHandle> texBgl = MakeLayout(device, 0, texEntries, 2);
        Result<PipelineLayoutHandle> texPl = texBgl.IsOk() ? MakePipelineLayout(device, &texBgl.Value(), 1)
                                                           : Result<PipelineLayoutHandle>::Failure(texBgl.GetError());
        Result<BufferHandle> uvQuad = MakeFloatBuffer(device, kQuadUV, 16);
        VertexBufferLayout uvVbl{0, 16, false};
        VertexAttribute uvAttrs[2] = {{0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Float32x2, 8}};
        Result<RenderPipelineHandle> texPipe = texPl.IsOk()
                ? MakePipeline(device, texPl.Value(), kFullUVVS, kTexturedColorFS, &uvVbl, 1, uvAttrs, 2, &ct, 1)
                : Result<RenderPipelineHandle>::Failure(texPl.GetError());
        if (samp.IsOk() && texBgl.IsOk() && texPipe.IsOk() && uvQuad.IsOk()) {
            BindGroupEntry fbEntries[2] = {
                    {0, BindGroupResource::FromTextureView(view)},
                    {1, BindGroupResource::FromSampler(samp.Value())},
            };
            Result<BindGroupHandle> fbBg = MakeBindGroup(device, texBgl.Value(), fbEntries, 2);
            NOVA_GL_CHECK(context, fbBg.IsOk());
            if (fbBg.IsOk()) {
                const u64 drawsBefore = device.GetSyncStats().nativeDrawCalls;
                const Result<void> fbDraw = DrawFullscreenAndSubmit(
                        device, allocator, texPipe.Value(), fbBg.Value(), true, uvQuad.Value(), 4, 1, view, 8, 8,
                        ColorF{0.0f, 0.0f, 0.0f, 1.0f});
                NOVA_GL_CHECK(context, fbDraw.IsErr() && fbDraw.Code() == ErrorCode::InvalidState);
                NOVA_GL_CHECK(context, device.GetSyncStats().nativeDrawCalls == drawsBefore);
                NOVA_GL_CHECK(context, device.PollGlError() == 0);
            }
        }
    }
}

void CaseGl21(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    TextureHandle target{};
    TextureViewHandle view{};
    NOVA_GL_CHECK(context, MakeTarget(device, 16, 16, target, view));
    Result<BufferHandle> quadBuf = MakeFloatBuffer(device, kFullPosQuad, 8);
    Result<PipelineLayoutHandle> emptyPl = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, quadBuf.IsOk() && emptyPl.IsOk());
    if (quadBuf.IsErr() || emptyPl.IsErr()) {
        return;
    }
    VertexBufferLayout vbl{0, 8, false};
    VertexAttribute pa{0, 0, VertexFormat::Float32x2, 0};
    ColorTargetState ct = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> whitePipe = MakePipeline(
            device, emptyPl.Value(), kFullPosVS, kWhiteFS, &vbl, 1, &pa, 1, &ct, 1);
    NOVA_GL_CHECK(context, whitePipe.IsOk());
    if (whitePipe.IsErr()) {
        return;
    }

    auto submitWithVpSc = [&](ViewportRect vp, Rect2D sc) -> Result<SubmissionToken> {
        CommandStream stream;
        if (stream.Initialize(allocator, 2048, 32).IsErr()) {
            return Result<SubmissionToken>::Failure(Error{ErrorCode::OutOfMemory, StringView("T"), StringView("init"), 0});
        }
        CommandBeginRenderPassPayload bp{};
        bp.colorCount = 1u;
        bp.colorAttachments[0].view = view;
        bp.colorAttachments[0].loadOp = LoadOp::Clear;
        bp.colorAttachments[0].storeOp = StoreOp::Store;
        bp.colorAttachments[0].clearValue = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
        CommandSetPipelinePayload sp{whitePipe.Value()};
        CommandSetVertexBufferPayload svb{0u, 0u, quadBuf.Value(), 0u};
        CommandSetViewportPayload svp{vp};
        CommandSetScissorPayload ssc{sc};
        CommandDrawPayload dp{4u, 1u, 0u, 0u};
        CommandEndRenderPassPayload ep{1u};
        (void)stream.Append(CommandOp::BeginRenderPass, &bp, sizeof(bp));
        (void)stream.Append(CommandOp::SetPipeline, &sp, sizeof(sp));
        (void)stream.Append(CommandOp::SetVertexBuffer, &svb, sizeof(svb));
        (void)stream.Append(CommandOp::SetViewport, &svp, sizeof(svp));
        (void)stream.Append(CommandOp::SetScissor, &ssc, sizeof(ssc));
        (void)stream.Append(CommandOp::Draw, &dp, sizeof(dp));
        (void)stream.Append(CommandOp::EndRenderPass, &ep, sizeof(ep));
        CommandReference refs[3] = {
                {ResourceKind::TextureView, view.value},
                {ResourceKind::RenderPipeline, whitePipe.Value().value},
                {ResourceKind::Buffer, quadBuf.Value().value},
        };
        Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                allocator, stream.Bytes(), {}, {}, Span<const CommandReference>(refs, 3), stream.CommandCount(),
                device.GetEpoch());
        if (synth.IsErr()) {
            return Result<SubmissionToken>::Failure(synth.GetError());
        }
        return device.Submit(synth.Value());
    };

    static u8 pixels[16 * 16 * 4];
    auto countWhite = [&]() -> u32 {
        u32 count = 0u;
        for (u32 i = 0; i < 16u * 16u; ++i) {
            if (pixels[i * 4u] > 200u && pixels[i * 4u + 1u] > 200u && pixels[i * 4u + 2u] > 200u) {
                ++count;
            }
        }
        return count;
    };

    // 1. Fractional boundary viewport (0.5, 0.5, 15.5, 15.5) through CommandEncoder -> clamped safely to 15x15.
    {
        Result<CommandEncoder> encRes =
                BeginColorPass(device, allocator, view, 16, 16, ColorF{0.0f, 0.0f, 0.0f, 1.0f});
        NOVA_GL_CHECK(context, encRes.IsOk());
        if (encRes.IsOk()) {
            CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
            Result<void> s = enc.SetPipeline(whitePipe.Value());
            if (s.IsOk()) s = enc.SetVertexBuffer(0, quadBuf.Value(), 0);
            if (s.IsOk()) s = enc.SetViewport(ViewportRect{0.5f, 0.5f, 15.5f, 15.5f, 0.0f, 1.0f});
            if (s.IsOk()) s = enc.SetScissor(Rect2D{0, 0, 16, 16});
            if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
            if (s.IsOk()) s = enc.EndRenderPass();
            NOVA_GL_CHECK(context, s.IsOk());
            if (s.IsOk()) {
                NOVA_GL_CHECK(context, FinishAndSubmit(device, enc).IsOk());
            }
        }
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 225u); // 15 * 15
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 2. Oversized scissor (10, 5, 0xFFFFFFFF, 0xFFFFFFFF) clamps safely to (10, 5, 6, 11) -> 66 white pixels.
    {
        NOVA_GL_CHECK(context, submitWithVpSc(ViewportRect{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f},
                                              Rect2D{10, 5, 0xFFFFFFFFu, 0xFFFFFFFFu})
                                           .IsOk());
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 66u);
        NOVA_GL_CHECK(context, PixelMatches(pixels, 5 * 16 + 10, 255, 255, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 15 * 16 + 15, 255, 255, 255, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 4 * 16 + 10, 0, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(pixels, 5 * 16 + 9, 0, 0, 0, 255, 0));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 3. Out-of-bounds positive scissor (32, 32, 16, 16) clamps safely to empty -> 0 white pixels.
    {
        NOVA_GL_CHECK(context, submitWithVpSc(ViewportRect{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f},
                                              Rect2D{32, 32, 16, 16})
                                           .IsOk());
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 0u);
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 4. Oversized positive-origin viewports (including float-sum overflow) clamp safely to target bounds.
    {
        NOVA_GL_CHECK(context, submitWithVpSc(ViewportRect{0.0f, 0.0f, 100.0f, 100.0f, 0.0f, 1.0f},
                                              Rect2D{0, 0, 16, 16})
                                           .IsOk());
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 256u);

        NOVA_GL_CHECK(context, submitWithVpSc(ViewportRect{2.0f, 3.0f, 100.0f, 100.0f, 0.0f, 1.0f},
                                              Rect2D{0, 0, 16, 16})
                                           .IsOk());
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 182u); // 14 * 13

        // Finite float x + width overflow (> FLT_MAX) must widen to double and clamp without producing +Inf/0.
        NOVA_GL_CHECK(context, submitWithVpSc(ViewportRect{0.0f, 0.0f, 3.0e38f, 3.0e38f, 0.0f, 1.0f},
                                              Rect2D{0, 0, 16, 16})
                                           .IsOk());
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 256u);

        NOVA_GL_CHECK(context, submitWithVpSc(ViewportRect{3.0e38f, 0.0f, 3.0e38f, 16.0f, 0.0f, 1.0f},
                                              Rect2D{0, 0, 16, 16})
                                           .IsOk());
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(target, 0, Span<u8>(pixels, sizeof(pixels))).IsOk());
        NOVA_GL_CHECK(context, countWhite() == 0u);
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 5. Unified RHI structural contract: zero-extent scissors, negative-origin scissors/viewports,
    //    non-positive viewport extents, non-finite values, and invalid depth ranges are rejected cleanly
    //    with InvalidArgument and 0 GL errors across both CommandEncoder and stream/WebGL2 validation.
    {
        const ViewportRect validVp{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f};
        const Rect2D validSc{0, 0, 16, 16};

        const Rect2D invalidScissors[6] = {
                Rect2D{0, 0, 0, 0},   Rect2D{0, 0, 0, 16}, Rect2D{0, 0, 16, 0},
                Rect2D{-4, -4, 16, 16}, Rect2D{-1, 0, 16, 16}, Rect2D{0, -1, 16, 16},
        };
        for (u32 i = 0u; i < 6u; ++i) {
            const Result<SubmissionToken> res = submitWithVpSc(validVp, invalidScissors[i]);
            NOVA_GL_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidArgument);
        }

        float posInf = 0.0f;
        const u32 posInfBits = 0x7F800000u;
        memcpy(&posInf, &posInfBits, sizeof(posInf));
        float qNan = 0.0f;
        const u32 qNanBits = 0x7FC00000u;
        memcpy(&qNan, &qNanBits, sizeof(qNan));
        const ViewportRect invalidViewports[10] = {
                ViewportRect{-8.0f, -4.0f, 100.0f, 100.0f, 0.0f, 1.0f},
                ViewportRect{-1.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f},
                ViewportRect{0.0f, -1.0f, 16.0f, 16.0f, 0.0f, 1.0f},
                ViewportRect{0.0f, 0.0f, 0.0f, 16.0f, 0.0f, 1.0f},
                ViewportRect{0.0f, 0.0f, 16.0f, -4.0f, 0.0f, 1.0f},
                ViewportRect{0.0f, 0.0f, posInf, 16.0f, 0.0f, 1.0f},
                ViewportRect{qNan, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f},
                ViewportRect{0.0f, 0.0f, 16.0f, 16.0f, 0.8f, 0.2f},
                ViewportRect{0.0f, 0.0f, 16.0f, 16.0f, -0.1f, 1.0f},
                ViewportRect{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.1f},
        };
        for (u32 i = 0u; i < 10u; ++i) {
            const Result<SubmissionToken> res = submitWithVpSc(invalidViewports[i], validSc);
            NOVA_GL_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidArgument);
        }

        // Verify CommandEncoder enforces the exact same structural rejections before emitting commands.
        Result<CommandEncoder> encRes =
                BeginColorPass(device, allocator, view, 16, 16, ColorF{0.0f, 0.0f, 0.0f, 1.0f});
        NOVA_GL_CHECK(context, encRes.IsOk());
        if (encRes.IsOk()) {
            CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
            const u32 countBefore = enc.CommandCount();
            for (u32 i = 0u; i < 6u; ++i) {
                const Result<void> scRes = enc.SetScissor(invalidScissors[i]);
                NOVA_GL_CHECK(context, scRes.IsErr() && scRes.Code() == ErrorCode::InvalidArgument);
            }
            for (u32 i = 0u; i < 10u; ++i) {
                const Result<void> vpRes = enc.SetViewport(invalidViewports[i]);
                NOVA_GL_CHECK(context, vpRes.IsErr() && vpRes.Code() == ErrorCode::InvalidArgument);
            }
            NOVA_GL_CHECK(context, enc.CommandCount() == countBefore);
            enc.Abort();
        }
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }
}

void CaseGl22(TestContext& context) {
    WebGL2Device* devicePtr = g_state.device.Get();
    NOVA_GL_CHECK(context, devicePtr != nullptr);
    if (devicePtr == nullptr) {
        return;
    }
    WebGL2Device& device = *devicePtr;
    const AllocatorContext allocator = g_state.allocator.Context();

    TextureHandle texA{};
    TextureViewHandle viewA{};
    TextureHandle texB{};
    TextureViewHandle viewB{};
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, texA, viewA));
    NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, texB, viewB));
    Result<BufferHandle> quadPos = MakeFloatBuffer(device, kFullPosQuad, 8);
    Result<BufferHandle> quadUv = MakeFloatBuffer(device, kQuadUV, 16);
    Result<SamplerHandle> sampler = MakeNearestSampler(device);
    Result<PipelineLayoutHandle> emptyPl = MakePipelineLayout(device, nullptr, 0);
    NOVA_GL_CHECK(context, quadPos.IsOk() && quadUv.IsOk() && sampler.IsOk() && emptyPl.IsOk());
    if (quadPos.IsErr() || quadUv.IsErr() || sampler.IsErr() || emptyPl.IsErr()) {
        return;
    }

    VertexBufferLayout posVbl{0, 8, false};
    VertexAttribute posAttr{0, 0, VertexFormat::Float32x2, 0};
    ColorTargetState noMaskBlend = MakeColorTarget(Format::RGBA8Unorm, true, BlendFactor::SrcAlpha,
                                                   BlendFactor::OneMinusSrcAlpha, BlendOp::Add, 0x00u);
    ColorTargetState opaqueCt = MakeColorTarget(Format::RGBA8Unorm);
    Result<RenderPipelineHandle> maskedPipe = MakePipeline(
            device, emptyPl.Value(), kFullPosVS, kRedFS, &posVbl, 1, &posAttr, 1, &noMaskBlend, 1);
    Result<RenderPipelineHandle> greenPipe = MakePipeline(
            device, emptyPl.Value(), kFullPosVS, kGreenFS, &posVbl, 1, &posAttr, 1, &opaqueCt, 1);
    Result<RenderPipelineHandle> bluePipe = MakePipeline(
            device, emptyPl.Value(), kFullPosVS, kBlueFS, &posVbl, 1, &posAttr, 1, &opaqueCt, 1);
    NOVA_GL_CHECK(context, maskedPipe.IsOk() && greenPipe.IsOk() && bluePipe.IsOk());
    if (maskedPipe.IsErr() || greenPipe.IsErr() || bluePipe.IsErr()) {
        return;
    }

    // 1. After EndRenderPass with narrow scissor + writeMask=0 + blend + offscreen FBO:
    //    FBO must be unbound (0) and GL_SCISSOR_TEST must be disabled, and a following LoadOp::Load
    //    pass renders full target cleanly without stale scissor or writeMask.
    {
        Rect2D narrow{2, 2, 3, 3};
        NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(
                                       device, allocator, maskedPipe.Value(), BindGroupHandle{}, false, quadPos.Value(),
                                       4, 1, viewA, 8, 8, ColorF{1.0f, 0.0f, 0.0f, 1.0f}, TextureViewHandle{}, 1.0f,
                                       false, &narrow)
                                           .IsOk());
#if defined(__EMSCRIPTEN__)
        const int fboAfterEnd = EM_ASM_INT({ return GLctx.getParameter(GLctx.FRAMEBUFFER_BINDING) ? 1 : 0; });
        const int scissorAfterEnd = EM_ASM_INT({ return GLctx.isEnabled(GLctx.SCISSOR_TEST) ? 1 : 0; });
        NOVA_GL_CHECK(context, fboAfterEnd == 0);
        NOVA_GL_CHECK(context, scissorAfterEnd == 0);
#endif
        // Follow immediately with a LoadOp::Load pass (no clear) using greenPipe.
        Result<CommandEncoder> encRes = MakeEncoder(device, allocator, "gl22_load_pass");
        NOVA_GL_CHECK(context, encRes.IsOk());
        if (encRes.IsOk()) {
            CommandEncoder enc = static_cast<CommandEncoder&&>(encRes.Value());
            RenderPassColorAttachment ca;
            ca.view = viewA;
            ca.loadOp = LoadOp::Load;
            ca.storeOp = StoreOp::Store;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            Result<void> s = enc.BeginRenderPass(pass);
            if (s.IsOk()) s = enc.SetPipeline(greenPipe.Value());
            if (s.IsOk()) s = enc.SetVertexBuffer(0, quadPos.Value(), 0);
            if (s.IsOk()) s = enc.Draw(4, 1, 0, 0);
            if (s.IsOk()) s = enc.EndRenderPass();
            NOVA_GL_CHECK(context, s.IsOk());
            if (s.IsOk()) {
                NOVA_GL_CHECK(context, FinishAndSubmit(device, enc).IsOk());
            }
        }
        static u8 px[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(texA, 0, Span<u8>(px, sizeof(px))).IsOk());
        NOVA_GL_CHECK(context, PixelMatches(px, 0, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, PixelMatches(px, 7 * 8 + 7, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 2. Ping-pong render targets (Pass 1 samples texA -> writes texB; Pass 2 samples texB -> writes texA):
    //    Proactive unbinding of cached texture units prevents stale feedback-loop GL errors.
    {
        BindingLayoutEntry texEntries[2] = {
                {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {1, BindingType::Sampler, ShaderStage::Fragment, 1},
        };
        Result<BindGroupLayoutHandle> texBgl = MakeLayout(device, 0, texEntries, 2);
        Result<PipelineLayoutHandle> texPl = texBgl.IsOk() ? MakePipelineLayout(device, &texBgl.Value(), 1)
                                                           : Result<PipelineLayoutHandle>::Failure(texBgl.GetError());
        VertexBufferLayout uvVbl{0, 16, false};
        VertexAttribute uvAttrs[2] = {{0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Float32x2, 8}};
        Result<RenderPipelineHandle> texPipe = texPl.IsOk()
                ? MakePipeline(device, texPl.Value(), kFullUVVS, kTexturedColorFS, &uvVbl, 1, uvAttrs, 2, &opaqueCt, 1)
                : Result<RenderPipelineHandle>::Failure(texPl.GetError());
        if (texBgl.IsOk() && texPipe.IsOk()) {
            BindGroupEntry entriesA[2] = {
                    {0, BindGroupResource::FromTextureView(viewA)},
                    {1, BindGroupResource::FromSampler(sampler.Value())},
            };
            BindGroupEntry entriesB[2] = {
                    {0, BindGroupResource::FromTextureView(viewB)},
                    {1, BindGroupResource::FromSampler(sampler.Value())},
            };
            Result<BindGroupHandle> bgA = MakeBindGroup(device, texBgl.Value(), entriesA, 2);
            Result<BindGroupHandle> bgB = MakeBindGroup(device, texBgl.Value(), entriesB, 2);
            NOVA_GL_CHECK(context, bgA.IsOk() && bgB.IsOk());
            if (bgA.IsOk() && bgB.IsOk()) {
                // texA is green from step 1 -> sample texA into texB (texB becomes green).
                NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(
                                               device, allocator, texPipe.Value(), bgA.Value(), true, quadUv.Value(), 4,
                                               1, viewB, 8, 8, ColorF{0.0f, 0.0f, 0.0f, 1.0f})
                                                   .IsOk());
                // Now immediately sample texB into texA (texA was bound on unit 0 in previous pass!).
                NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(
                                               device, allocator, texPipe.Value(), bgB.Value(), true, quadUv.Value(), 4,
                                               1, viewA, 8, 8, ColorF{0.0f, 0.0f, 0.0f, 1.0f})
                                                   .IsOk());
                static u8 px[8 * 8 * 4];
                NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(texA, 0, Span<u8>(px, sizeof(px))).IsOk());
                NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 255, 0, 255, 0));
                NOVA_GL_CHECK(context, device.PollGlError() == 0);
            }
        }
    }

    // 3. Dry-run mid-pass failure: valid Clear + Draw #1 followed by invalid Draw #2 -> zero GL mutations!
    {
        const WebGL2SyncStats before = device.GetSyncStats();
        CommandStream stream;
        NOVA_GL_CHECK(context, stream.Initialize(allocator, 2048, 32).IsOk());
        CommandBeginRenderPassPayload bp{};
        bp.colorCount = 1u;
        bp.colorAttachments[0].view = viewA;
        bp.colorAttachments[0].loadOp = LoadOp::Clear;
        bp.colorAttachments[0].storeOp = StoreOp::Store;
        bp.colorAttachments[0].clearValue = ColorF{1.0f, 1.0f, 1.0f, 1.0f};
        CommandSetPipelinePayload sp{bluePipe.Value()};
        CommandSetVertexBufferPayload svb{0u, 0u, quadPos.Value(), 0u};
        CommandDrawPayload goodDraw{4u, 1u, 0u, 0u};
        CommandDrawPayload badDraw{100u, 1u, 0u, 0u}; // OOB vertexCount!
        CommandEndRenderPassPayload ep{1u};
        (void)stream.Append(CommandOp::BeginRenderPass, &bp, sizeof(bp));
        (void)stream.Append(CommandOp::SetPipeline, &sp, sizeof(sp));
        (void)stream.Append(CommandOp::SetVertexBuffer, &svb, sizeof(svb));
        (void)stream.Append(CommandOp::Draw, &goodDraw, sizeof(goodDraw));
        (void)stream.Append(CommandOp::Draw, &badDraw, sizeof(badDraw));
        (void)stream.Append(CommandOp::EndRenderPass, &ep, sizeof(ep));
        CommandReference refs[3] = {
                {ResourceKind::TextureView, viewA.value},
                {ResourceKind::RenderPipeline, bluePipe.Value().value},
                {ResourceKind::Buffer, quadPos.Value().value},
        };
        Result<CommandBuffer> synth = CommandBuffer::CreateSyntheticForTest(
                allocator, stream.Bytes(), {}, {}, Span<const CommandReference>(refs, 3), stream.CommandCount(),
                device.GetEpoch());
        NOVA_GL_CHECK(context, synth.IsOk());
        if (synth.IsOk()) {
            const Result<SubmissionToken> res = device.Submit(synth.Value());
            NOVA_GL_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidArgument);
            const WebGL2SyncStats after = device.GetSyncStats();
            NOVA_GL_CHECK(context, after.nativeClearCalls == before.nativeClearCalls);
            NOVA_GL_CHECK(context, after.nativeDrawCalls == before.nativeDrawCalls);
            NOVA_GL_CHECK(context, after.fencesCreated == before.fencesCreated);
        }
        // texA must still hold green from step 2 (not white clear or blue draw).
        static u8 px[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(texA, 0, Span<u8>(px, sizeof(px))).IsOk());
        NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 255, 0, 255, 0));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }

    // 4. Runtime GL error cleanup: inject a live GL error before Submit; ExecuteCommandBuffer must catch it,
    //    clean up bound FBO/program/VAO/scissor/blend/state cache, leave live gl.getError() == 0, and allow
    //    subsequent valid passes to render cleanly with 0 GL errors!
    {
#if defined(__EMSCRIPTEN__)
        EM_ASM({ GLctx.enable(0xDEAD); });
#endif
        const Result<void> failedRun = DrawFullscreenAndSubmit(
                device, allocator, maskedPipe.Value(), BindGroupHandle{}, false, quadPos.Value(), 4, 1, viewB, 8, 8,
                ColorF{0.0f, 0.0f, 0.0f, 1.0f});
#if defined(__EMSCRIPTEN__)
        NOVA_GL_CHECK(context, failedRun.IsErr() && failedRun.Code() == ErrorCode::InternalError);
        const int liveErr = EM_ASM_INT({ return GLctx.getError(); });
        const int fboBound = EM_ASM_INT({ return GLctx.getParameter(GLctx.FRAMEBUFFER_BINDING) ? 1 : 0; });
        const int progBound = EM_ASM_INT({ return GLctx.getParameter(GLctx.CURRENT_PROGRAM) ? 1 : 0; });
        const int vaoBound = EM_ASM_INT({ return GLctx.getParameter(GLctx.VERTEX_ARRAY_BINDING) ? 1 : 0; });
        const int scissorOn = EM_ASM_INT({ return GLctx.isEnabled(GLctx.SCISSOR_TEST) ? 1 : 0; });
        const int blendOn = EM_ASM_INT({ return GLctx.isEnabled(GLctx.BLEND) ? 1 : 0; });
        NOVA_GL_CHECK(context, liveErr == 0);
        NOVA_GL_CHECK(context, fboBound == 0);
        NOVA_GL_CHECK(context, progBound == 0);
        NOVA_GL_CHECK(context, vaoBound == 0);
        NOVA_GL_CHECK(context, scissorOn == 0);
        NOVA_GL_CHECK(context, blendOn == 0);
        // Drain recorded lastGlError once, then subsequent PollGlError() must be 0.
        const u32 capturedErr = device.PollGlError();
        NOVA_GL_CHECK(context, capturedErr != 0u);
        NOVA_GL_CHECK(context, device.PollGlError() == 0u);
#else
        (void)failedRun;
#endif
        // Subsequent valid draw into a fresh target must succeed with exact blue pixels and 0 GL errors.
        TextureHandle recoveryTex{};
        TextureViewHandle recoveryView{};
        NOVA_GL_CHECK(context, MakeTarget(device, 8, 8, recoveryTex, recoveryView));
        NOVA_GL_CHECK(context, DrawFullscreenAndSubmit(
                                       device, allocator, bluePipe.Value(), BindGroupHandle{}, false, quadPos.Value(),
                                       4, 1, recoveryView, 8, 8, ColorF{0.0f, 0.0f, 0.0f, 1.0f})
                                           .IsOk());
        static u8 px[8 * 8 * 4];
        NOVA_GL_CHECK(context, device.ReadTextureRGBA8TopLeft(recoveryTex, 0, Span<u8>(px, sizeof(px))).IsOk());
        NOVA_GL_CHECK(context, PixelMatches(px, 4 * 8 + 4, 0, 0, 255, 255, 0));
        NOVA_GL_CHECK(context, device.PollGlError() == 0);
    }
}

} // namespace

extern "C" {

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_webgl2_phase1() {
    TestContext& context = g_state.context;
    printf("NOVA_WEBGL2_TESTS start\n");
    context.BeginCase("GL-01 context probe and dynamic limits");
    CaseGl01(context);
    context.EndCase();
    context.BeginCase("GL-02 buffer mapping, readback and WASM heap growth");
    CaseGl02(context);
    context.EndCase();
    context.BeginCase("GL-03 texture uploads and pixel alignment");
    CaseGl03(context);
    context.EndCase();
    context.BeginCase("GL-04 framebuffer construction and attachment validation");
    CaseGl04(context);
    context.EndCase();
    context.BeginCase("GL-05 texture unit assignment and limit failure");
    CaseGl05(context);
    context.EndCase();
    context.BeginCase("GL-06 std140 uniform block layout validation");
    CaseGl06(context);
    context.EndCase();
    context.BeginCase("GL-07 shader compile/link diagnostics and program preservation");
    CaseGl07(context);
    context.EndCase();
    context.BeginCase("GL-08 VAO instancing and divisor reset");
    CaseGl08(context);
    context.EndCase();
    context.BeginCase("GL-09 coordinate translation and two-pass resampling");
    CaseGl09(context);
    context.EndCase();
    context.BeginCase("GL-10 state cache, blending and invalidation");
    CaseGl10(context);
    context.EndCase();
    context.BeginCase("GL-12 WriteBuffer zero-UploadRing, PBO sub-region copy, alternating CPU upload");
    CaseGl12(context);
    context.EndCase();
    context.BeginCase("GL-13 Default FBO 0 presentation and Direct/OffscreenFbo orientation");
    CaseGl13(context);
    context.EndCase();
    context.BeginCase("GL-14 Stencil write and test");
    CaseGl14(context);
    context.EndCase();
    context.BeginCase("GL-15 Dual-sampler Linear vs Nearest, explicit programDesc, and Mipmap");
    CaseGl15(context);
    context.EndCase();
    context.BeginCase("GL-16 Integer vertex attributes precision and Unorm8x4");
    CaseGl16(context);
    context.EndCase();
    context.BeginCase("GL-17 Shared GL programs, VAO/UBO/Texture cache and force-rebind parity");
    CaseGl17(context);
    context.EndCase();
    context.BeginCase("GL-19 Zero-count draws/copies, firstInstance guard and self-copy validation");
    CaseGl19(context);
    context.EndCase();
    context.BeginCase("GL-20 OOB vertex/index offsets, bind-group layout, UBO alignment and feedback loop");
    CaseGl20(context);
    context.EndCase();
    context.BeginCase("GL-21 Scissor/viewport negative and oversized clamping safety");
    CaseGl21(context);
    context.EndCase();
    context.BeginCase("GL-22 Render-pass end state, ping-pong coherence and partial-pass error cleanup");
    CaseGl22(context);
    context.EndCase();
    context.BeginCase("GL-18 In-stream barriers, bad-tail zero-write, backendId reuse and async fence");
    g_state.gl18CaseOpen = true;
    CaseGl18BeginAsync(context);
    printf("NOVA_WEBGL2_PHASE1 failures=%llu checks=%llu\n",
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.checks));
    return context.failures == 0 ? 0 : 1;
}

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_webgl2_poll_fence() {
    WebGL2Device* devicePtr = g_state.device.Get();
    if (devicePtr == nullptr) {
        return 1;
    }
    ++g_state.gl18PollTicks;
    devicePtr->Poll();
    return devicePtr->GetSyncStats().inFlightBatches == 0u ? 1 : 0;
}

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_webgl2_begin_loss() {
    TestContext& context = g_state.context;
    if (g_state.gl18CaseOpen) {
        CaseGl18FinishAsync(context);
        context.EndCase();
        g_state.gl18CaseOpen = false;
    }
    context.BeginCase("GL-11 context loss, old-epoch rejection and restore");
    g_state.gl11CaseOpen = true;
    CaseGl11BeginLoss(context);
    return context.failures == 0 ? 0 : 1;
}

#if defined(__EMSCRIPTEN__)
__attribute__((used))
#endif
int nova_webgl2_phase2() {
    TestContext& context = g_state.context;
    if (!g_state.gl11CaseOpen) {
        context.BeginCase("GL-11 context loss, old-epoch rejection and restore");
        g_state.gl11CaseOpen = true;
    }
    CaseGl11Restore(context);
    context.EndCase();
    printf("NOVA_WEBGL2_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    printf("NOVA_WEBGL2_TESTS %s\n", context.failures == 0 ? "PASS" : "FAIL");
    return context.failures == 0 ? 0 : 1;
}

} // extern "C"

int main() {
    printf("NOVA_WEBGL2_TESTS modular entry points: nova_webgl2_phase1, nova_webgl2_phase2\n");
    return 0;
}
