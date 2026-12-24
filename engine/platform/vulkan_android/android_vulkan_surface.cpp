#include "android_vulkan_surface.hpp"

#include <new>
#include <stdint.h>
#include <string.h>
#include <utility>

#if defined(NOVA_ANDROID_VULKAN_DRIVER)
#include "vulkan_device.hpp"
#include "commands/command_encoder.hpp"
#include <android/native_window.h>
#include <vulkan/vulkan_core.h>
#endif

namespace nova::platform::vulkan_android {

#if defined(NOVA_ANDROID_VULKAN_DRIVER)
Result<Unique<rhi::VulkanDevice>> OpenAndroidVulkanDevice(
        AllocatorContext allocator, void* nativeWindow, rhi::ISurface& surface,
        rhi::VulkanDiagnostics& diagnostics, bool validation) noexcept {
    using OpenResult = Result<Unique<rhi::VulkanDevice>>;
    if (!nativeWindow || !allocator.IsValid()) {
        return OpenResult::Failure({ErrorCode::InvalidArgument, StringView("Platform.VulkanAndroid"),
                                    StringView("invalid native window or allocator"), 0});
    }
    auto device = MakeUnique<rhi::VulkanDevice>(allocator, allocator);
    if (!device) {
        return OpenResult::Failure({ErrorCode::OutOfMemory, StringView("Platform.VulkanAndroid"),
                                    StringView("VulkanDevice allocation"), 0});
    }
    auto opened = device->Open(nativeWindow, surface, diagnostics, validation);
    if (opened.IsErr()) {
        return OpenResult::Failure(opened.GetError());
    }
    return OpenResult::Success(std::move(device));
}
#endif

namespace {

using rhi::Extent2D;
using rhi::Format;
using rhi::SurfaceState;
using rhi::u32;

constexpr u32 kMaxSurfaceExtent = 65535u;
constexpr u32 kMinSwapchainImages = 2u;
constexpr u32 kMaxSwapchainImages = 16u;

[[nodiscard]] constexpr bool IsValidPreTransform(PreTransform t) noexcept {
    return t == PreTransform::Identity || t == PreTransform::Rotate90 ||
           t == PreTransform::Rotate180 || t == PreTransform::Rotate270;
}

[[nodiscard]] Error MakeVkAndroidError(ErrorCode code, const char* msg) noexcept {
    return Error{code, StringView("Platform.VulkanAndroid"), StringView(msg), 0};
}

void CopyName(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

#if defined(NOVA_ANDROID_VULKAN_DRIVER)
[[nodiscard]] PreTransform FromVkTransform(VkSurfaceTransformFlagBitsKHR bit) noexcept {
    switch (bit) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: return PreTransform::Rotate90;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return PreTransform::Rotate180;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return PreTransform::Rotate270;
        default: return PreTransform::Identity;
    }
}
#endif

} // namespace

namespace detail {

struct Impl {
    AllocatorContext allocator{};
    bool mockMode = false;
    bool validation = false;
    bool mailboxPresent = false;
    u32 requestedMinImages = 3;
    SurfaceState state = SurfaceState::Active;
    u32 nextMockImage = 0;
    bool acquired = false;
    u32 acquiredIndex = 0;
    u32 acquiredGeneration = 0;
    u32 acquiredSurfaceGeneration = 0;
    u32 surfaceGeneration = 0;
    void* activeNativeWindow = nullptr;
    AndroidVulkanStats stats{};
    String lastDiagnostic;

#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    ANativeWindow* window = nullptr;
    rhi::VulkanDiagnostics diagnostics{};
    Unique<rhi::VulkanDevice> device;
    rhi::SwapchainHandle chain{};
    rhi::SwapchainImage image{};
#endif

    explicit Impl(AllocatorContext alloc) noexcept : allocator(alloc), lastDiagnostic(alloc) {}

    void SetDiag(const char* msg) noexcept {
        (void)lastDiagnostic.TryAssign(StringView(msg != nullptr ? msg : ""));
    }

#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    Result<void> Attach(AndroidVulkanSurface& surface, void* nativeWindow, AndroidVulkanInfo& info) noexcept {
        if (!nativeWindow) {
            return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "ANativeWindow is null"));
        }
        window = static_cast<ANativeWindow*>(nativeWindow);
        ANativeWindow_acquire(window);
        diagnostics = {};
        auto opened = OpenAndroidVulkanDevice(allocator, window, surface, diagnostics, validation);
        if (!opened) {
            DestroyAll();
            return Result<void>::Failure(opened.GetError());
        }
        device = std::move(opened.Value());
        if (diagnostics.startup.selected < diagnostics.startup.examined &&
            diagnostics.startup.selected < rhi::vulkan::Startup::kMaxAdapters) {
            info.apiVersion = diagnostics.startup.adapters[diagnostics.startup.selected].apiVersion;
        } else {
            info.apiVersion = 0u;
        }
        CopyName(info.deviceName, sizeof(info.deviceName), diagnostics.adapter);
        info.isRealAndroidVulkan = true;
        info.surfaceCreated = true;
        activeNativeWindow = nativeWindow;
        return Result<void>::Success();
    }

    Result<void> Configure(AndroidVulkanSurface& surface, AndroidVulkanInfo& info, u32 width, u32 height) noexcept {
        if (chain) {
            auto resized = device->ReconfigureSwapchain(chain, width, height);
            if (!resized) {
                return resized;
            }
        } else if (width && height) {
            rhi::SwapchainDesc desc{};
            desc.surface = &surface;
            desc.width = width;
            desc.height = height;
            desc.format = info.format;
            desc.imageCount = requestedMinImages;
            desc.vsync = !mailboxPresent;
            auto created = device->CreateSwapchain(desc);
            if (!created && desc.format == Format::RGBA8Srgb &&
                created.GetError().code == ErrorCode::UnsupportedPlatform) {
                desc.format = Format::RGBA8Unorm;
                created = device->CreateSwapchain(desc);
            }
            if (!created) {
                return Result<void>::Failure(created.GetError());
            }
            chain = created.Value();
            info.format = desc.format;
        }
        info.imageCount = diagnostics.imageCount;
        info.preTransform = FromVkTransform(static_cast<VkSurfaceTransformFlagBitsKHR>(diagnostics.surfaceTransform));
        return Result<void>::Success();
    }

    // The legacy index-only probe has no renderer. Submit a real clear pass
    // so the image has defined contents and a valid layout before presentation.
    // The application shell owns its own commands via OpenAndroidVulkanDevice.
    Result<void> PresentProbeFrame() noexcept {
        rhi::CommandEncoder encoder;
        auto result = encoder.Initialize(*device, allocator);
        rhi::RenderPassColorAttachment color{};
        color.view = image.view;
        color.clearValue = {0.05f, 0.10f, 0.16f, 1.0f};
        rhi::RenderPassDesc pass{};
        pass.colorAttachments = {&color, 1};
        if (result) {
            result = encoder.BeginRenderPass(pass);
        }
        if (result) {
            result = encoder.EndRenderPass();
        }
        if (!result) {
            return result;
        }
        auto commands = encoder.Finish();
        if (!commands) {
            return Result<void>::Failure(commands.GetError());
        }
        auto token = device->Submit(commands.Value());
        if (!token) {
            return Result<void>::Failure(token.GetError());
        }
        acquired = false;
        return device->Present(chain, image, token.Value());
    }
#endif

    void DestroyAll() noexcept {
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
        device.Reset();
        chain = {};
        image = {};
        if (window) {
            ANativeWindow_release(window);
            window = nullptr;
        }
#endif
        activeNativeWindow = nullptr;
        acquired = false;
        acquiredGeneration = 0;
        acquiredSurfaceGeneration = 0;
    }
};

} // namespace detail

bool AndroidVulkanSurface::IsAndroidVulkanAvailable() noexcept {
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    return true;
#else
    return false;
#endif
}

AndroidVulkanSurface::AndroidVulkanSurface(detail::Impl* impl, const AndroidVulkanInfo& info) noexcept
    : m_impl(impl), m_info(info) {}

AndroidVulkanSurface::~AndroidVulkanSurface() {
    if (m_impl != nullptr) {
        AllocatorContext alloc = m_impl->allocator;
        m_impl->DestroyAll();
        m_impl->~Impl();
        (void)alloc.DeallocateRaw(m_impl, sizeof(detail::Impl), alignof(detail::Impl));
        m_impl = nullptr;
    }
}

Result<Unique<AndroidVulkanSurface>> AndroidVulkanSurface::Create(
        AllocatorContext allocator, const AndroidVulkanConfig& config, String* outDiagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::InvalidArgument, "allocator context is invalid"));
    }

#if !defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!config.enableMockDriverForTests) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssign(StringView("Android Vulkan surface requires NOVA_ANDROID_VULKAN_DRIVER runtime"));
        }
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::UnsupportedPlatform, "Android Vulkan requires Android platform"));
    }
#endif

#if defined(NOVA_SHIPPING)
    if (config.enableMockDriverForTests) {
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::UnsupportedPlatform, "mock driver disabled in shipping"));
    }
#endif
    if (config.minImageCount != 0u &&
        (config.minImageCount < kMinSwapchainImages || config.minImageCount > kMaxSwapchainImages)) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssign(StringView("minImageCount must be 0 or in [2, 16]"));
        }
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::InvalidArgument, "invalid minImageCount"));
    }
    if (config.width > kMaxSurfaceExtent || config.height > kMaxSurfaceExtent) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssign(StringView("surface extent exceeds maximum bounds"));
        }
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::InvalidArgument, "surface extent out of range"));
    }
    void* raw = allocator.AllocateRaw(sizeof(detail::Impl), alignof(detail::Impl));
    if (raw == nullptr) {
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::OutOfMemory, "failed to allocate AndroidVulkanSurface impl"));
    }
    detail::Impl* impl = new (raw) detail::Impl(allocator);
    impl->validation = config.enableValidation;
    impl->mailboxPresent = config.mailboxPresent;
    impl->requestedMinImages = config.minImageCount > 0 ? config.minImageCount : 3u;
    impl->surfaceGeneration = 1u;

    auto cleanup = [&]() {
        impl->DestroyAll();
        impl->~Impl();
        (void)allocator.DeallocateRaw(impl, sizeof(detail::Impl), alignof(detail::Impl));
    };

    AndroidVulkanInfo info{};

    info.format = config.preferSrgb ? Format::RGBA8Srgb : Format::RGBA8Unorm;
    if (config.enableMockDriverForTests) {
        impl->mockMode = true;
        impl->activeNativeWindow = config.nativeWindow;
        info.isRealAndroidVulkan = false;
        info.surfaceCreated = true;
        info.apiVersion = (1u << 22) | (3u << 12);
        info.imageCount = impl->requestedMinImages;
        CopyName(info.deviceName, sizeof(info.deviceName), "AndroidVulkanContractMockGPU");
    }

    Unique<AndroidVulkanSurface> surf = MakeUnique<AndroidVulkanSurface>(allocator, impl, info);
    if (!surf) {
        cleanup();
        return Result<Unique<AndroidVulkanSurface>>::Failure(
                MakeVkAndroidError(ErrorCode::OutOfMemory, "failed to allocate AndroidVulkanSurface"));
    }
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!impl->mockMode) {
        auto attached = impl->Attach(*surf, config.nativeWindow, surf->m_info);
        if (!attached) {
            if (outDiagnostic) {
                (void)outDiagnostic->TryAssign(attached.GetError().message);
            }
            return Result<Unique<AndroidVulkanSurface>>::Failure(attached.GetError());
        }
    }
#endif
    auto resized = surf->Resize(config.width, config.height);
    if (!resized) {
        if (outDiagnostic) {
            (void)outDiagnostic->TryAssign(resized.GetError().message);
        }
        return Result<Unique<AndroidVulkanSurface>>::Failure(resized.GetError());
    }
    if (outDiagnostic != nullptr) {
        (void)outDiagnostic->TryAssign(StringView("Android Vulkan surface created"));
    }
    return Result<Unique<AndroidVulkanSurface>>::Success(std::move(surf));
}

Extent2D AndroidVulkanSurface::Extent() const noexcept { return m_info.extent; }
SurfaceState AndroidVulkanSurface::State() const noexcept {
    return m_impl != nullptr ? m_impl->state : SurfaceState::Lost;
}
Format AndroidVulkanSurface::PreferredFormat() const noexcept { return m_info.format; }

void AndroidVulkanSurface::Recover() noexcept {
    if (m_impl == nullptr || m_impl->state != SurfaceState::OutOfDate || !m_info.surfaceCreated) {
        return;
    }
    // Clear any stale in-flight acquisition from the invalidated swapchain generation before rebuild.
    m_impl->acquired = false;
    m_impl->acquiredGeneration = 0;
    m_impl->acquiredSurfaceGeneration = 0;
    if (m_info.extent.width > 0 && m_info.extent.height > 0) {
        if (Resize(m_info.extent.width, m_info.extent.height, m_info.preTransform).IsOk()) {
            m_impl->stats.outOfDateRecoveries += 1u;
        }
    }
}

AndroidVulkanStats AndroidVulkanSurface::Stats() const noexcept {
    return m_impl != nullptr ? m_impl->stats : AndroidVulkanStats{};
}

StringView AndroidVulkanSurface::LastDiagnostic() const noexcept {
    return m_impl != nullptr ? m_impl->lastDiagnostic.View() : StringView();
}

u32 AndroidVulkanSurface::SurfaceGeneration() const noexcept {
    return m_impl != nullptr ? m_impl->surfaceGeneration : 0u;
}

void* AndroidVulkanSurface::ActiveNativeWindow() const noexcept {
    return (m_impl != nullptr && m_info.surfaceCreated) ? m_impl->activeNativeWindow : nullptr;
}

bool AndroidVulkanSurface::MatchesNativeWindow(const void* nativeWindow) const noexcept {
    return m_impl != nullptr && m_info.surfaceCreated && nativeWindow != nullptr &&
           m_impl->activeNativeWindow == nativeWindow;
}

bool AndroidVulkanSurface::IsGenerationCurrent(u32 surfaceGeneration, u32 swapchainGeneration) const noexcept {
    return m_impl != nullptr && m_info.surfaceCreated && m_info.swapchainActive &&
           m_impl->state == SurfaceState::Active &&
           surfaceGeneration != 0u && swapchainGeneration != 0u &&
           m_impl->surfaceGeneration == surfaceGeneration &&
           m_info.swapchainGeneration == swapchainGeneration;
}

Result<void> AndroidVulkanSurface::Resize(u32 width, u32 height, PreTransform transform) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (!IsValidPreTransform(transform)) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "invalid pre-transform"));
    }
    if (width > kMaxSurfaceExtent || height > kMaxSurfaceExtent) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "surface extent out of range"));
    }
    if (!m_info.surfaceCreated || m_impl->acquired) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "surface detached or image pending"));
    }
    if (width == 0 || height == 0) {
        m_info.extent = {0, 0};
        m_info.swapchainActive = false;
        m_impl->state = SurfaceState::Minimized;
        m_impl->acquired = false;
        m_impl->acquiredGeneration = 0;
        m_impl->acquiredSurfaceGeneration = 0;
        return Result<void>::Success();
    }
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!m_impl->mockMode) {
        m_impl->state = SurfaceState::Active;
        auto configured = m_impl->Configure(*this, m_info, width, height);
        if (!configured) {
            m_impl->state = configured.GetError().code == ErrorCode::DeviceLost ?
                            SurfaceState::Lost : SurfaceState::OutOfDate;
            m_info.swapchainActive = false;
            (void)m_impl->lastDiagnostic.TryAssign(configured.GetError().message);
            return configured;
        }
        transform = m_info.preTransform;
    }
#endif
    m_info.extent = {width, height};
    m_info.preTransform = transform;
    m_info.swapchainActive = true;
    m_info.swapchainGeneration += 1u;
    m_impl->stats.swapchainRebuilds += 1u;
    m_impl->state = SurfaceState::Active;
    m_impl->acquired = false;
    m_impl->acquiredGeneration = 0;
    m_impl->acquiredSurfaceGeneration = 0;
    return Result<void>::Success();
}

Result<void> AndroidVulkanSurface::SuspendSurface() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (!m_info.surfaceCreated) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "surface already suspended"));
    }
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!m_impl->mockMode) {
        m_impl->DestroyAll();
    } else
#endif
    {
        m_impl->activeNativeWindow = nullptr;
        m_impl->acquired = false;
        m_impl->acquiredGeneration = 0;
        m_impl->acquiredSurfaceGeneration = 0;
    }
    m_info.surfaceCreated = false;
    m_info.swapchainActive = false;
    m_info.extent = {0, 0};
    m_impl->state = SurfaceState::Minimized;
    m_impl->stats.suspendCount += 1u;
    return Result<void>::Success();
}

Result<void> AndroidVulkanSurface::SuspendSurface(const void* expectedNativeWindow) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (!MatchesNativeWindow(expectedNativeWindow)) {
        m_impl->SetDiag("stale or mismatched ANativeWindow rejected in SuspendSurface");
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "stale native window handle"));
    }
    return SuspendSurface();
}

Result<void> AndroidVulkanSurface::ResumeSurface(void* nativeWindow, u32 width, u32 height) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (m_info.surfaceCreated) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "suspend before resume"));
    }
    if (nativeWindow == nullptr) {
        m_impl->SetDiag("null ANativeWindow rejected in ResumeSurface");
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "ANativeWindow is null"));
    }
    if (width > kMaxSurfaceExtent || height > kMaxSurfaceExtent) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "surface extent out of range"));
    }
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!m_impl->mockMode) {
        auto attached = m_impl->Attach(*this, nativeWindow, m_info);
        if (!attached) {
            return attached;
        }
    } else
#endif
    {
        m_impl->activeNativeWindow = nativeWindow;
    }
    m_info.surfaceCreated = true;
    const u32 previousSurfaceGen = m_impl->surfaceGeneration;
    m_impl->surfaceGeneration += 1u;
    auto resized = Resize(width, height, m_info.preTransform);
    if (!resized) {
        m_impl->DestroyAll();
        m_info.surfaceCreated = false;
        m_info.swapchainActive = false;
        m_info.extent = {0, 0};
        m_impl->surfaceGeneration = previousSurfaceGen;
        if (m_impl->state != SurfaceState::Lost) {
            m_impl->state = SurfaceState::Minimized;
        }
        return resized;
    }
    m_impl->stats.resumeCount += 1u;
    return Result<void>::Success();
}

Result<u32> AndroidVulkanSurface::AcquireNextSwapchainImage() noexcept {
    if (m_impl == nullptr) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (m_impl->state == SurfaceState::OutOfDate) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "swapchain out of date"));
    }
    if (m_impl->state == SurfaceState::Minimized || !m_info.surfaceCreated || !m_info.swapchainActive) {
        m_impl->stats.zeroAreaSkips += 1u;
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "surface minimized or suspended"));
    }
    if (m_impl->acquired) {
        return Result<u32>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "image pending presentation"));
    }
    u32 idx = 0;
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!m_impl->mockMode) {
        auto next = m_impl->device->AcquireNextImage(m_impl->chain);
        if (!next) {
            if (next.GetError().code == ErrorCode::DeviceLost) {
                NotifyDeviceLost();
            } else if (next.GetError().position != VK_TIMEOUT) {
                NotifyOutOfDate();
            }
            (void)m_impl->lastDiagnostic.TryAssign(next.GetError().message);
            return Result<u32>::Failure(next.GetError());
        }
        m_impl->image = next.Value();
        idx = m_impl->image.imageIndex;
    } else
#endif
    {
        idx = m_impl->nextMockImage % (m_info.imageCount > 0 ? m_info.imageCount : 3u);
        m_impl->nextMockImage += 1u;
    }
    m_impl->acquired = true;
    m_impl->acquiredIndex = idx;
    m_impl->acquiredGeneration = m_info.swapchainGeneration;
    m_impl->acquiredSurfaceGeneration = m_impl->surfaceGeneration;
    m_impl->stats.framesAcquired += 1u;
    return Result<u32>::Success(idx);
}

Result<void> AndroidVulkanSurface::PresentSwapchainImage(u32 imageIndex) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (m_impl->state == SurfaceState::OutOfDate) {
        m_impl->acquired = false;
        m_impl->acquiredGeneration = 0;
        m_impl->acquiredSurfaceGeneration = 0;
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "swapchain out of date"));
    }
    if (m_impl->state == SurfaceState::Minimized || !m_info.surfaceCreated || !m_info.swapchainActive) {
        m_impl->acquired = false;
        m_impl->acquiredGeneration = 0;
        m_impl->acquiredSurfaceGeneration = 0;
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "surface minimized or suspended"));
    }
    if (!m_impl->acquired || imageIndex != m_impl->acquiredIndex) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidArgument, "image not acquired"));
    }
    if (m_impl->acquiredGeneration != m_info.swapchainGeneration ||
        m_impl->acquiredSurfaceGeneration != m_impl->surfaceGeneration) {
        m_impl->acquired = false;
        m_impl->acquiredGeneration = 0;
        m_impl->acquiredSurfaceGeneration = 0;
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "stale swapchain generation"));
    }
#if defined(NOVA_ANDROID_VULKAN_DRIVER)
    if (!m_impl->mockMode) {
        auto presented = m_impl->PresentProbeFrame();
        if (!presented) {
            if (presented.GetError().code == ErrorCode::DeviceLost) {
                NotifyDeviceLost();
            } else if (!m_impl->acquired) {
                NotifyOutOfDate();
            }
            (void)m_impl->lastDiagnostic.TryAssign(presented.GetError().message);
            return presented;
        }
    }
#endif
    m_impl->acquired = false;
    m_impl->acquiredGeneration = 0;
    m_impl->acquiredSurfaceGeneration = 0;
    m_impl->stats.framesPresented += 1u;
    return Result<void>::Success();
}

Result<void> AndroidVulkanSurface::PresentSwapchainImage(u32 imageIndex, u32 expectedSwapchainGeneration) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::InvalidState, "not initialized"));
    }
    if (m_impl->state == SurfaceState::Lost) {
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::DeviceLost, "Vulkan device lost"));
    }
    if (expectedSwapchainGeneration == 0u || expectedSwapchainGeneration != m_info.swapchainGeneration) {
        m_impl->SetDiag("stale swapchain generation rejected in PresentSwapchainImage");
        return Result<void>::Failure(MakeVkAndroidError(ErrorCode::SurfaceLost, "stale swapchain generation"));
    }
    return PresentSwapchainImage(imageIndex);
}

void AndroidVulkanSurface::NotifyOutOfDate() noexcept {
    if (m_impl != nullptr && m_impl->state == SurfaceState::Active && m_info.surfaceCreated) {
        m_impl->state = SurfaceState::OutOfDate;
        m_info.swapchainActive = false;
        m_impl->SetDiag("VK_ERROR_OUT_OF_DATE_KHR signaled");
    }
}

void AndroidVulkanSurface::NotifyDeviceLost() noexcept {
    if (m_impl != nullptr) {
        m_impl->state = SurfaceState::Lost;
        m_info.swapchainActive = false;
        m_impl->acquired = false;
        m_impl->acquiredGeneration = 0;
        m_impl->acquiredSurfaceGeneration = 0;
        m_impl->SetDiag("VK_ERROR_DEVICE_LOST signaled");
    }
}

} // namespace nova::platform::vulkan_android
