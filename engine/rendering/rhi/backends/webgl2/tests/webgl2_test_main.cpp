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
    const Result<void> drawn = DrawFullscreenAndSubmit(
            device, allocator, pipelineResult.Value(), BindGroupHandle{}, false, quadResult.Value(), 4, 1, targetView,
            16, 16, black);
    NOVA_GL_CHECK(context, drawn.IsOk());
    if (drawn.IsErr()) {
        PrintDeviceError("GL11.RestoredDraw", drawn.GetError());
    }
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
    Result<BufferHandle> quadBufferResult = MakeFloatBuffer(device, kQuadUV, 16);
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
    context.BeginCase("GL-11 context loss, old-epoch rejection and restore");
    g_state.gl11CaseOpen = true;
    CaseGl11BeginLoss(context);
    printf("NOVA_WEBGL2_PHASE1 failures=%llu checks=%llu\n",
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.checks));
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
