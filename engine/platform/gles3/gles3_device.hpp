#pragma once

#include <stddef.h>
#include <stdint.h>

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

inline constexpr rhi::u32 kGles3HeaderAbiVersion = 1u;
inline constexpr rhi::u32 kGles3DefaultSurfaceWidth = 128u;
inline constexpr rhi::u32 kGles3DefaultSurfaceHeight = 128u;
inline constexpr size_t kGles3DefaultUploadRingBytes = 256u * 1024u;
inline constexpr rhi::u32 kGles3MaxTextureMipLevels = 32u;
inline constexpr size_t kGles3InfoStringCapacity = 128u;
inline constexpr size_t kGles3RendererStringCapacity = 256u;

// OpenGL ES 3.0.6 guaranteed implementation minimums (Tables 6.28-6.30).
inline constexpr rhi::i32 kGles3MinMaxTextureSize = 2048;
inline constexpr rhi::i32 kGles3MinMax3DTextureSize = 256;
inline constexpr rhi::i32 kGles3MinMaxArrayTextureLayers = 256;
inline constexpr rhi::i32 kGles3MinMaxTextureImageUnits = 16;
inline constexpr rhi::i32 kGles3MinMaxCombinedTextureImageUnits = 32;
inline constexpr rhi::i32 kGles3MinMaxColorAttachments = 4;
inline constexpr rhi::i32 kGles3MinMaxDrawBuffers = 4;
inline constexpr rhi::i32 kGles3MinMaxVertexAttribs = 16;
inline constexpr rhi::i32 kGles3MinMaxUniformBlockSize = 16384;
inline constexpr rhi::i32 kGles3MinMaxUniformBufferBindings = 24;
inline constexpr rhi::i32 kGles3MaxUniformBufferOffsetAlignment = 256;
inline constexpr rhi::i32 kGles3MinMaxRenderbufferSize = 2048;
inline constexpr rhi::i32 kGles3MinMaxSamples = 4;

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

[[nodiscard]] constexpr bool IsValidGles3SurfaceExtent(rhi::u32 width, rhi::u32 height) noexcept {
    constexpr rhi::u32 kMaxEglDim = static_cast<rhi::u32>(INT32_MAX);
    return width > 0u && height > 0u && width <= kMaxEglDim && height <= kMaxEglDim;
}

[[nodiscard]] constexpr bool IsValidGles3DeviceDesc(const Gles3DeviceDesc& desc) noexcept {
    constexpr rhi::u32 kMaxEglInt = static_cast<rhi::u32>(INT32_MAX);
    return desc.width <= kMaxEglInt && desc.height <= kMaxEglInt && desc.swapInterval <= kMaxEglInt &&
           desc.uploadRingBytes > 0u;
}

[[nodiscard]] constexpr bool MeetsGles3SpecMinimumLimits(const Gles3ContextInfo& info) noexcept {
    const bool validUboAlign = info.uniformBufferOffsetAlignment > 0 &&
                               info.uniformBufferOffsetAlignment <= kGles3MaxUniformBufferOffsetAlignment &&
                               (info.uniformBufferOffsetAlignment & (info.uniformBufferOffsetAlignment - 1)) == 0;
    return info.maxTextureSize >= kGles3MinMaxTextureSize &&
           info.max3DTextureSize >= kGles3MinMax3DTextureSize &&
           info.maxArrayTextureLayers >= kGles3MinMaxArrayTextureLayers &&
           info.maxTextureImageUnits >= kGles3MinMaxTextureImageUnits &&
           info.maxCombinedTextureImageUnits >= kGles3MinMaxCombinedTextureImageUnits &&
           info.maxCombinedTextureImageUnits >= info.maxTextureImageUnits &&
           info.maxColorAttachments >= kGles3MinMaxColorAttachments &&
           info.maxDrawBuffers >= kGles3MinMaxDrawBuffers &&
           info.maxVertexAttribs >= kGles3MinMaxVertexAttribs &&
           info.maxUniformBlockSize >= kGles3MinMaxUniformBlockSize &&
           info.maxUniformBufferBindings >= kGles3MinMaxUniformBufferBindings && validUboAlign &&
           info.maxRenderbufferSize >= kGles3MinMaxRenderbufferSize && info.maxSamples >= kGles3MinMaxSamples;
}

[[nodiscard]] constexpr bool IsGles3ContextOperational(const Gles3ContextInfo& info) noexcept {
    return info.contextGeneration != 0u && !info.contextLost && !info.surfaceSuspended &&
           IsValidGles3SurfaceExtent(info.surfaceWidth, info.surfaceHeight);
}

[[nodiscard]] constexpr rhi::u32 ComputeGles3UnpackAlignment(rhi::u32 bytesPerRow) noexcept {
    if ((bytesPerRow % 8u) == 0u) {
        return 8u;
    }
    if ((bytesPerRow % 4u) == 0u) {
        return 4u;
    }
    if ((bytesPerRow % 2u) == 0u) {
        return 2u;
    }
    return 1u;
}

[[nodiscard]] constexpr bool IsValidGles3TextureUpload(const Gles3TextureUpload& upload, rhi::u32 texWidth,
                                                       rhi::u32 texHeight, rhi::u32 texMipLevels,
                                                       rhi::u32 bytesPerBlock, size_t dataBytes) noexcept {
    constexpr rhi::u32 kMaxGlInt = static_cast<rhi::u32>(INT32_MAX);
    if (!upload.texture.IsValid() || texWidth == 0u || texHeight == 0u || texWidth > kMaxGlInt ||
        texHeight > kMaxGlInt || texMipLevels == 0u || bytesPerBlock == 0u) {
        return false;
    }
    if (upload.mipLevel >= texMipLevels || upload.mipLevel >= kGles3MaxTextureMipLevels || upload.arrayLayer != 0u) {
        return false;
    }
    const rhi::u32 mipW = texWidth >> upload.mipLevel;
    const rhi::u32 mipH = texHeight >> upload.mipLevel;
    const rhi::u32 extentW = mipW != 0u ? mipW : 1u;
    const rhi::u32 extentH = mipH != 0u ? mipH : 1u;
    const rhi::u32 w = upload.width > 0u ? upload.width : extentW;
    const rhi::u32 h = upload.height > 0u ? upload.height : extentH;
    if (upload.originX >= extentW || upload.originY >= extentH || upload.originX > kMaxGlInt ||
        upload.originY > kMaxGlInt || w > kMaxGlInt || h > kMaxGlInt || w > extentW - upload.originX ||
        h > extentH - upload.originY) {
        return false;
    }
    const rhi::u64 tightRowBytes = static_cast<rhi::u64>(w) * static_cast<rhi::u64>(bytesPerBlock);
    if (upload.bytesPerRow == 0u && tightRowBytes > static_cast<rhi::u64>(UINT32_MAX)) {
        return false;
    }
    const rhi::u32 rowBytes = upload.bytesPerRow > 0u ? upload.bytesPerRow : static_cast<rhi::u32>(tightRowBytes);
    if (static_cast<rhi::u64>(rowBytes) < tightRowBytes || (rowBytes % bytesPerBlock) != 0u ||
        (rowBytes / bytesPerBlock) > kMaxGlInt) {
        return false;
    }
    const rhi::u64 precedingRows = static_cast<rhi::u64>(h - 1u);
    if (precedingRows > 0u && static_cast<rhi::u64>(rowBytes) > (UINT64_MAX - tightRowBytes) / precedingRows) {
        return false;
    }
    const rhi::u64 neededBytes = static_cast<rhi::u64>(rowBytes) * precedingRows + tightRowBytes;
    return static_cast<rhi::u64>(dataBytes) >= neededBytes;
}

// ABI-preserving layout, ownership, and GLES3 surface/device limit invariants.
static_assert(kGles3HeaderAbiVersion == 1u && kGles3DefaultSurfaceWidth == 128u &&
                  kGles3DefaultSurfaceHeight == 128u && kGles3DefaultUploadRingBytes == 256u * 1024u &&
                  kGles3MaxTextureMipLevels == 32u,
              "GLES3 header ABI constants must remain stable");
static_assert(__is_standard_layout(Gles3DeviceDesc) && __is_trivially_copyable(Gles3DeviceDesc) &&
                  offsetof(Gles3DeviceDesc, nativeWindow) == 0u &&
                  sizeof(Gles3DeviceDesc) >= sizeof(void*) + sizeof(size_t) + 3u * sizeof(rhi::u32) + 4u,
              "Gles3DeviceDesc ABI layout must remain stable");
static_assert(__is_standard_layout(Gles3ContextInfo) && __is_trivially_copyable(Gles3ContextInfo) &&
                  sizeof(Gles3ContextInfo) == 968u && alignof(Gles3ContextInfo) == 4u &&
                  sizeof(Gles3ContextInfo::eglVendor) == kGles3InfoStringCapacity &&
                  sizeof(Gles3ContextInfo::eglVersion) == kGles3InfoStringCapacity &&
                  sizeof(Gles3ContextInfo::vendor) == kGles3InfoStringCapacity &&
                  sizeof(Gles3ContextInfo::renderer) == kGles3RendererStringCapacity &&
                  sizeof(Gles3ContextInfo::version) == kGles3InfoStringCapacity &&
                  sizeof(Gles3ContextInfo::shadingLanguageVersion) == kGles3InfoStringCapacity,
              "Gles3ContextInfo ABI layout must remain stable");
static_assert(__is_standard_layout(Gles3TextureUpload) && __is_trivially_copyable(Gles3TextureUpload) &&
                  sizeof(Gles3TextureUpload) == 40u && alignof(Gles3TextureUpload) == 8u &&
                  offsetof(Gles3TextureUpload, texture) == 0u && offsetof(Gles3TextureUpload, mipLevel) == 8u &&
                  offsetof(Gles3TextureUpload, bytesPerRow) == 32u,
              "Gles3TextureUpload ABI layout must remain stable");
static_assert(__is_standard_layout(Gles3StateCacheStats) && __is_trivially_copyable(Gles3StateCacheStats) &&
                  sizeof(Gles3StateCacheStats) == 168u && alignof(Gles3StateCacheStats) == 8u,
              "Gles3StateCacheStats ABI layout must remain stable");
namespace detail {
template <typename T>
concept Gles3CopyConstructible = requires(const T& v) { T(v); };

template <typename T>
concept Gles3CopyAssignable = requires(T& a, const T& b) { a = b; };
} // namespace detail

static_assert(!detail::Gles3CopyConstructible<Gles3Device> && !detail::Gles3CopyAssignable<Gles3Device>,
              "Gles3Device must remain non-copyable");
static_assert(IsValidGles3DeviceDesc(Gles3DeviceDesc{}) &&
                  !IsValidGles3DeviceDesc(Gles3DeviceDesc{nullptr, 128u, 128u, true, false, false, 1u, 0u, false}) &&
                  !IsValidGles3DeviceDesc(
                      Gles3DeviceDesc{nullptr, static_cast<rhi::u32>(INT32_MAX) + 1u, 128u, true, false, false, 1u,
                                      kGles3DefaultUploadRingBytes, false}),
              "IsValidGles3DeviceDesc must reject zero uploadRingBytes and EGLint overflow");
static_assert(IsValidGles3SurfaceExtent(1u, 1u) && IsValidGles3SurfaceExtent(4096u, 4096u) &&
                  !IsValidGles3SurfaceExtent(0u, 128u) && !IsValidGles3SurfaceExtent(128u, 0u) &&
                  !IsValidGles3SurfaceExtent(static_cast<rhi::u32>(INT32_MAX) + 1u, 128u),
              "IsValidGles3SurfaceExtent must enforce [1, INT32_MAX]");
static_assert(ComputeGles3UnpackAlignment(1u) == 1u && ComputeGles3UnpackAlignment(2u) == 2u &&
                  ComputeGles3UnpackAlignment(4u) == 4u && ComputeGles3UnpackAlignment(8u) == 8u &&
                  ComputeGles3UnpackAlignment(65u) == 1u && ComputeGles3UnpackAlignment(130u) == 2u,
              "ComputeGles3UnpackAlignment must match GL_UNPACK_ALIGNMENT rules");
static_assert(!MeetsGles3SpecMinimumLimits(Gles3ContextInfo{}),
              "Zero-initialized Gles3ContextInfo must not satisfy GLES3 minimum limits");
static_assert(MeetsGles3SpecMinimumLimits(Gles3ContextInfo{
                  false, true, false, false, 1u, 128u, 128u, true, kGles3MinMaxTextureSize,
                  kGles3MinMax3DTextureSize, kGles3MinMaxArrayTextureLayers, kGles3MinMaxTextureImageUnits,
                  kGles3MinMaxCombinedTextureImageUnits, kGles3MinMaxColorAttachments, kGles3MinMaxDrawBuffers,
                  kGles3MinMaxVertexAttribs, kGles3MinMaxUniformBlockSize, kGles3MinMaxUniformBufferBindings,
                  kGles3MaxUniformBufferOffsetAlignment, kGles3MinMaxRenderbufferSize, kGles3MinMaxSamples}),
              "GLES3 minimum spec baseline must pass MeetsGles3SpecMinimumLimits");
static_assert(!MeetsGles3SpecMinimumLimits(Gles3ContextInfo{
                  false, true, false, false, 1u, 128u, 128u, true, kGles3MinMaxTextureSize,
                  kGles3MinMax3DTextureSize, kGles3MinMaxArrayTextureLayers, kGles3MinMaxTextureImageUnits,
                  kGles3MinMaxCombinedTextureImageUnits, kGles3MinMaxColorAttachments, kGles3MinMaxDrawBuffers,
                  kGles3MinMaxVertexAttribs, kGles3MinMaxUniformBlockSize, kGles3MinMaxUniformBufferBindings,
                  300, kGles3MinMaxRenderbufferSize, kGles3MinMaxSamples}),
              "Non-power-of-two or >256 UBO alignment must fail MeetsGles3SpecMinimumLimits");
static_assert(IsGles3ContextOperational(Gles3ContextInfo{false, true, false, false, 1u, 320u, 240u}) &&
                  !IsGles3ContextOperational(Gles3ContextInfo{false, true, true, false, 1u, 320u, 240u}) &&
                  !IsGles3ContextOperational(Gles3ContextInfo{false, true, false, true, 1u, 320u, 240u}) &&
                  !IsGles3ContextOperational(Gles3ContextInfo{false, true, false, false, 0u, 320u, 240u}),
              "IsGles3ContextOperational must reject lost, suspended, zero-generation, or zero-extent contexts");
static_assert(IsValidGles3TextureUpload(Gles3TextureUpload{rhi::TextureHandle{1u}, 0u, 0u, 0u, 0u, 65u, 37u, 65u},
                                        65u, 37u, 1u, 1u, 65u * 37u) &&
                  !IsValidGles3TextureUpload(Gles3TextureUpload{rhi::TextureHandle{1u}, 0u, 0u, 0u, 0u, 65u, 37u, 65u},
                                             65u, 37u, 1u, 1u, 65u * 37u - 1u) &&
                  !IsValidGles3TextureUpload(Gles3TextureUpload{rhi::TextureHandle{0u}, 0u, 0u, 0u, 0u, 4u, 4u, 16u},
                                             4u, 4u, 1u, 4u, 64u) &&
                  !IsValidGles3TextureUpload(Gles3TextureUpload{rhi::TextureHandle{1u}, 1u, 0u, 0u, 0u, 4u, 4u, 16u},
                                             4u, 4u, 1u, 4u, 64u) &&
                  !IsValidGles3TextureUpload(Gles3TextureUpload{rhi::TextureHandle{1u}, 0u, 1u, 0u, 0u, 4u, 4u, 16u},
                                             4u, 4u, 1u, 4u, 64u) &&
                  !IsValidGles3TextureUpload(
                      Gles3TextureUpload{rhi::TextureHandle{1u}, 0u, 0u, 0u, 0u, 1u, 0x80000000u, 1u}, 1u,
                      0x80000000u, 1u, 1u, static_cast<size_t>(0x80000000u)) &&
                  !IsValidGles3TextureUpload(
                      Gles3TextureUpload{rhi::TextureHandle{1u}, 0u, 0u, 0x80000000u, 0u, 1u, 1u, 1u}, 0x80000001u, 1u,
                      1u, 1u, 1u) &&
                  !IsValidGles3TextureUpload(
                      Gles3TextureUpload{rhi::TextureHandle{1u}, 0u, 0u, 0u, 0x80000000u, 1u, 1u, 1u}, 1u, 0x80000001u,
                      1u, 1u, 1u),
              "IsValidGles3TextureUpload must enforce handle, mip/layer, GLint/GLsizei bounds, and byte-size contracts");

} // namespace nova::rhi::gles3
