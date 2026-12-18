#pragma once

#include "device/device.hpp"
#include "device/device_base.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::rhi::gles3 {

namespace detail {
struct Impl;
}

struct Gles3DeviceDesc {
    // Opaque ANativeWindow* on Android; nullptr requests a pbuffer offscreen EGL surface.
    void* nativeWindow = nullptr;
    rhi::u32 width = 128;
    rhi::u32 height = 128;
    bool depth = true;
    bool stencil = false;
    bool srgbSurface = false;
    rhi::u32 swapInterval = 1;
    size_t uploadRingBytes = 256u * 1024u;
    // Allows host non-Android test suites to exercise full state-cache, FBO,
    // command replay, resize/suspend/resume, and EGL_CONTEXT_LOST contracts.
    bool enableMockDriverForTests = false;
};

struct Gles3ContextInfo {
    bool isRealAndroidEgl = false;
    bool isPbuffer = false;
    bool contextLost = false;
    bool surfaceSuspended = false;
    rhi::u32 contextGeneration = 0;
    rhi::u32 surfaceWidth = 0;
    rhi::u32 surfaceHeight = 0;
    bool supportsEtc2 = false;

    rhi::i32 maxTextureSize = 0;
    rhi::i32 max3DTextureSize = 0;
    rhi::i32 maxArrayTextureLayers = 0;
    rhi::i32 maxTextureImageUnits = 0;
    rhi::i32 maxCombinedTextureImageUnits = 0;
    rhi::i32 maxColorAttachments = 0;
    rhi::i32 maxDrawBuffers = 0;
    rhi::i32 maxVertexAttribs = 0;
    rhi::i32 maxUniformBlockSize = 0;
    rhi::i32 maxUniformBufferBindings = 0;
    rhi::i32 uniformBufferOffsetAlignment = 0;
    rhi::i32 maxRenderbufferSize = 0;
    rhi::i32 maxSamples = 0;

    char eglVendor[128] = {};
    char eglVersion[128] = {};
    char vendor[128] = {};
    char renderer[256] = {};
    char version[128] = {};
    char shadingLanguageVersion[128] = {};
};

struct Gles3TextureUpload {
    rhi::TextureHandle texture{};
    rhi::u32 mipLevel = 0;
    rhi::u32 arrayLayer = 0;
    rhi::u32 originX = 0;
    rhi::u32 originY = 0;
    rhi::u32 width = 0;
    rhi::u32 height = 0;
    rhi::u32 bytesPerRow = 0;
};

struct Gles3StateCacheStats {
    rhi::u64 programApplies = 0;
    rhi::u64 programSkips = 0;
    rhi::u64 blendApplies = 0;
    rhi::u64 blendSkips = 0;
    rhi::u64 depthApplies = 0;
    rhi::u64 depthSkips = 0;
    rhi::u64 cullApplies = 0;
    rhi::u64 cullSkips = 0;
    rhi::u64 viewportApplies = 0;
    rhi::u64 viewportSkips = 0;
    rhi::u64 scissorApplies = 0;
    rhi::u64 scissorSkips = 0;
    rhi::u64 fboBinds = 0;
    rhi::u64 drawCalls = 0;
    rhi::u64 drawIndexedCalls = 0;
    rhi::u64 bufferUploads = 0;
    rhi::u64 textureUploads = 0;
    rhi::u64 copyBufferCalls = 0;
    rhi::u64 copyTextureCalls = 0;
    rhi::u64 swapBuffersCalls = 0;
    rhi::u64 invalidations = 0;
};

// Android native OpenGL ES 3.0 + EGL RHI backend (Tier 0).
// Public header is strictly STL-free and never leaks EGL/GLES3/Android headers.
class Gles3Device final : public DeviceBase {
public:
    ~Gles3Device() override;
    Gles3Device(const Gles3Device&) = delete;
    Gles3Device& operator=(const Gles3Device&) = delete;

    [[nodiscard]] static bool IsAndroidEglAvailable() noexcept;
    [[nodiscard]] static Result<Unique<Gles3Device>> Create(
            AllocatorContext allocator, const Gles3DeviceDesc& desc = Gles3DeviceDesc{},
            String* outDiagnostic = nullptr) noexcept;

    [[nodiscard]] const Gles3ContextInfo& GetContextInfo() const noexcept { return m_contextInfo; }
    [[nodiscard]] Gles3StateCacheStats GetStateCacheStats() const noexcept;
    [[nodiscard]] rhi::u32 LastUnpackAlignment() const noexcept;
    [[nodiscard]] rhi::i32 LastViewportGlY() const noexcept;
    [[nodiscard]] rhi::i32 LastScissorGlY() const noexcept;
    [[nodiscard]] StringView LastDiagnostic() const noexcept;

    void InvalidateStateCache() noexcept;

    // Android Activity surface lifecycle management (preserves EGLContext across surface loss).
    [[nodiscard]] Result<void> SuspendSurface() noexcept;
    [[nodiscard]] Result<void> ResumeSurface(void* nativeWindow, rhi::u32 width, rhi::u32 height) noexcept;
    [[nodiscard]] Result<void> ResizeSurface(rhi::u32 width, rhi::u32 height) noexcept;
    void NotifyExternalContextLost() noexcept;

    [[nodiscard]] Result<void> WriteTexturePixels(const Gles3TextureUpload& upload,
                                                  Span<const rhi::u8> data) noexcept;
    [[nodiscard]] Result<void> ReadTextureRGBA8TopLeft(TextureHandle texture, rhi::u32 mipLevel,
                                                       Span<rhi::u8> outRGBA8) noexcept;

    // DeviceBase overrides hooking real GLES3/EGL resource & command execution.
    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override;
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override;
    [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) override;
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override;
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override;

    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, rhi::u64 offset, Span<const rhi::u8> data) override;
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) override;
    void Poll() noexcept override;
    [[nodiscard]] Result<SwapchainImage> AcquireNextImage(SwapchainHandle swapchain) override;
    [[nodiscard]] Result<void> WaitIdle() override;
    [[nodiscard]] Result<void> Present(SwapchainHandle swapchain, const SwapchainImage& image,
                                       SubmissionToken token) override;

protected:
    void OnBackendDestroy(ResourceKind kind, rhi::u64 handleRaw, rhi::u64 backendId) noexcept override;

private:
    template <typename U, typename... Args>
    friend Unique<U> nova::MakeUnique(AllocatorContext allocator, Args&&... args) noexcept;

    Gles3Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                detail::Impl* impl, const Gles3ContextInfo& info) noexcept;

    detail::Impl* m_impl = nullptr;
    Gles3ContextInfo m_contextInfo{};
};

} // namespace nova::rhi::gles3
