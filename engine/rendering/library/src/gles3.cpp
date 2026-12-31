#include "graphics_internal.hpp"

#include "gles3_device.hpp"

#include <android/log.h>
#include <android/native_window.h>
#include <inttypes.h>

namespace nova::graphics::detail {
namespace {

class AndroidGlesSurface final : public rhi::ISurface {
public:
    AndroidGlesSurface(ANativeWindow* nativeWindow, rhi::Extent2D size) noexcept
        : m_window(nativeWindow), m_extent(size) {}

    [[nodiscard]] rhi::Extent2D Extent() const noexcept override { return m_extent; }
    [[nodiscard]] rhi::SurfaceState State() const noexcept override {
        return m_window ? rhi::SurfaceState::Active : rhi::SurfaceState::Lost;
    }
    [[nodiscard]] rhi::Format PreferredFormat() const noexcept override { return rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}

    void UpdateExtent(rhi::Extent2D size) noexcept { m_extent = size; }
    [[nodiscard]] ANativeWindow* Window() const noexcept { return m_window; }

private:
    ANativeWindow* m_window = nullptr;
    rhi::Extent2D m_extent{};
};

struct Gles3Host {
    Gles3Host(AllocatorContext alloc, ANativeWindow* window, rhi::Extent2D size) noexcept
        : allocator(alloc), surface(window, size), extent(size) {}

    ~Gles3Host() noexcept { device.Reset(); }

    AllocatorContext allocator;
    AndroidGlesSurface surface;
    rhi::Extent2D extent;
    rhi::SwapchainImage acquired{};
    Unique<rhi::gles3::Gles3Device> device{};
    bool shutdownDrained = false;
    bool bindingFailed = false;
};

// Preserve GL's driver-provided bytes in one logcat line, including quotes and
// backslashes. GLES exposes strings here, not numeric PCI vendor/device IDs.
template <size_t N>
void EncodeGlString(const char (&source)[N], char (&encoded)[2 * N]) noexcept {
    constexpr char digits[] = "0123456789abcdef";
    size_t i = 0;
    for (; i + 1 < N && source[i]; ++i) {
        const auto byte = static_cast<unsigned char>(source[i]);
        encoded[2 * i] = digits[byte >> 4];
        encoded[2 * i + 1] = digits[byte & 15];
    }
    encoded[2 * i] = 0;
}

void LogContext(const rhi::gles3::Gles3ContextInfo& info, const Surface& target) noexcept {
    char vendor[2 * sizeof(info.vendor)];
    char renderer[2 * sizeof(info.renderer)];
    char version[2 * sizeof(info.version)];
    EncodeGlString(info.vendor, vendor);
    EncodeGlString(info.renderer, renderer);
    EncodeGlString(info.version, version);
    __android_log_print(ANDROID_LOG_INFO, "NovaGraphics",
                        "NOVA_GLES3 {\"backend\":\"gles3\",\"targetGeneration\":%" PRIu64
                        ",\"width\":%u,\"height\":%u,\"realEgl\":%s,\"pbuffer\":%s,\"vendorHex\":\"%s\","
                        "\"rendererHex\":\"%s\",\"versionHex\":\"%s\"}",
                        target.generation, info.surfaceWidth, info.surfaceHeight, info.isRealAndroidEgl ? "true" : "false",
                        info.isPbuffer ? "true" : "false", vendor, renderer, version);
}

Status Failure(const Error& error) noexcept {
    switch (error.code) {
        case ErrorCode::UnsupportedPlatform:
            return Status::Unsupported;
        case ErrorCode::OutOfCapacity:
        case ErrorCode::OutOfMemory:
            return Status::Capacity;
        case ErrorCode::DeviceLost:
        case ErrorCode::SurfaceLost:
            return Status::Unavailable;
        case ErrorCode::InvalidHandle:
            return Status::Stale;
        case ErrorCode::InvalidArgument:
            return Status::Invalid;
        default:
            return Status::Failed;
    }
}

// Android can report a new native-window size while the current EGLSurface
// still has the preceding buffer geometry. Rebind only that surface, retaining
// the context, device and resources. Never publish an unverified swapchain.
Status MatchWindow(Gles3Host& host, const Surface& target, rhi::Extent2D chain) noexcept {
    const auto& info = host.device->GetContextInfo();
    if (host.device->IsLost() || info.contextLost) {
        return Status::Unavailable;
    }
    const uint32_t width = info.surfaceWidth;
    const uint32_t height = info.surfaceHeight;
    if (width == target.width && height == target.height) {
        return Status::Ok;
    }
    if (host.device->CompletedSubmissionValue() < host.device->LastSubmittedToken().value) {
        return Status::Pending;
    }
    const auto rebound = host.device->ResumeSurface(target.window, target.width, target.height);
    Status status = Status::Ok;
    if (rebound.IsErr()) {
        host.bindingFailed = true;
        status = Failure(rebound.GetError());
    } else if (host.device->IsLost() || info.contextLost) {
        status = Status::Unavailable;
    } else if (info.surfaceWidth != target.width || info.surfaceHeight != target.height) {
        status = Status::Pending;
    }
    __android_log_print(
        status == Status::Ok || status == Status::Pending ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "NovaGraphics",
        "NOVA_GLES_SURFACE requested=%ux%u live=%ux%u chain=%ux%u rebound=%ux%u status=%u", target.width, target.height,
        width, height, chain.width, chain.height, rebound.IsOk() ? info.surfaceWidth : 0u,
        rebound.IsOk() ? info.surfaceHeight : 0u, static_cast<unsigned>(status));
    return status;
}

bool PollShutdown(Backend& backend) noexcept {
    auto* host = static_cast<Gles3Host*>(backend.host);
    if (!host || !host->device) {
        return true;
    }
    if (host->shutdownDrained || host->device->IsLost()) {
        return true;
    }
    host->device->Poll();
    if (host->device->IsLost() ||
        host->device->CompletedSubmissionValue() >= host->device->LastSubmittedToken().value) {
        host->shutdownDrained = true;
        return true;
    }
    return false;
}

bool OwnsImage(const Gles3Host& host, const rhi::SwapchainImage& image) noexcept {
    const auto& held = host.acquired;
    return held.valid && rhi::IsValidSwapchainImage(image, host.device->GetEpoch()) && held.epoch == image.epoch &&
           held.imageIndex == image.imageIndex && held.texture == image.texture && held.view == image.view;
}

} // namespace

Status OpenBackend(Backend& backend, AllocatorContext allocator, const Surface& target) noexcept {
    if (backend.host || backend.gpu || backend.chain) {
        return Status::Conflict;
    }
    if (target.canvas) {
        return Status::Unsupported;
    }
    if (!target.window || !target.width || !target.height || !allocator.IsValid()) {
        return Status::Invalid;
    }
    auto* nativeWindow = static_cast<ANativeWindow*>(target.window);
    auto host = MakeUnique<Gles3Host>(allocator, allocator, nativeWindow, rhi::Extent2D{target.width, target.height});
    if (!host) {
        return Status::Capacity;
    }
    rhi::gles3::Gles3DeviceDesc desc{};
    desc.nativeWindow = target.window;
    desc.width = target.width;
    desc.height = target.height;
    desc.depth = false;
    desc.stencil = false;
    auto created = rhi::gles3::Gles3Device::Create(allocator, desc);
    if (created.IsErr()) {
        return Failure(created.GetError());
    }
    host->device = std::move(created.Value());
    const Status matched = MatchWindow(*host.Get(), target, {});
    if (matched != Status::Ok) {
        return matched;
    }
    rhi::SwapchainDesc chainDesc{};
    chainDesc.label = "NovaGraphicsGLES3";
    chainDesc.surface = &host->surface;
    chainDesc.width = target.width;
    chainDesc.height = target.height;
    chainDesc.format = rhi::Format::RGBA8Unorm;
    chainDesc.imageCount = 3;
    chainDesc.vsync = true;
    const auto chain = host->device->CreateSwapchain(chainDesc);
    if (chain.IsErr()) {
        return Failure(chain.GetError());
    }
    backend.chain = chain.Value();
    backend.gpu = host->device.Get();
    backend.pollShutdown = PollShutdown;
    backend.adapterVendor = 0;
    backend.adapterDevice = 0;
    LogContext(host->device->GetContextInfo(), target);
    backend.host = host.Release();
    return Status::Ok;
}

void CloseBackend(Backend& backend) noexcept {
    auto* host = static_cast<Gles3Host*>(backend.host);
    if (host) {
        if (backend.chain && !host->acquired.valid && !host->device->IsLost()) {
            (void)host->device->DestroySwapchain(backend.chain);
        }
        const AllocatorContext allocator = host->allocator;
        host->~Gles3Host();
        (void)allocator.DeallocateRaw(host, sizeof(Gles3Host), alignof(Gles3Host));
    }
    backend = {};
}

Status ResizeTarget(Backend& backend, const Surface& target) noexcept {
    auto* host = static_cast<Gles3Host*>(backend.host);
    if (!host || !backend.chain || host->device->IsLost() || host->device->GetContextInfo().contextLost ||
        !target.window || target.window != host->surface.Window() || !target.width || !target.height) {
        return Status::Unavailable;
    }
    if (host->acquired.valid || host->bindingFailed) {
        return Status::Unavailable;
    }
    host->device->Poll();
    if (host->device->IsLost() || host->device->GetContextInfo().contextLost) {
        return Status::Unavailable;
    }
    const rhi::Extent2D previous = host->extent;
    const auto surfaceResized = host->device->ResizeSurface(target.width, target.height);
    if (surfaceResized.IsErr()) {
        return Failure(surfaceResized.GetError());
    }
    const Status matched = MatchWindow(*host, target, previous);
    if (matched != Status::Ok) {
        // Keep the chain extent for a verified rollback. Prevent acquisition
        // until the surface and chain agree, including while the GPU drains.
        host->surface.UpdateExtent({});
        return matched;
    }
    const auto chainResized = host->device->ReconfigureSwapchain(backend.chain, target.width, target.height);
    if (chainResized.IsErr()) {
        bool restored = false;
        if (previous.width && previous.height && !host->device->IsLost() &&
            !host->device->GetContextInfo().contextLost) {
            if (host->device->ResizeSurface(previous.width, previous.height).IsOk()) {
                const auto& info = host->device->GetContextInfo();
                restored = !host->device->IsLost() && !info.contextLost && info.surfaceWidth == previous.width &&
                           info.surfaceHeight == previous.height;
            }
        }
        if (restored) {
            host->surface.UpdateExtent(previous);
        } else {
            // Fail closed when the live EGL surface extent cannot be restored to match the old swapchain.
            host->extent = {0, 0};
            host->surface.UpdateExtent(host->extent);
        }
        return Failure(chainResized.GetError());
    }
    host->extent = {target.width, target.height};
    host->surface.UpdateExtent(host->extent);
    return Status::Ok;
}

Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    auto* host = static_cast<Gles3Host*>(backend.host);
    if (!host || host->device->IsLost() || !host->surface.Extent().width || !host->surface.Extent().height) {
        return Status::Unavailable;
    }
    host->device->Poll();
    if (host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!host->acquired.valid) {
        const auto next = host->device->AcquireNextImage(backend.chain);
        if (next.IsErr()) {
            return Failure(next.GetError());
        }
        host->acquired = next.Value();
    }
    image = host->acquired;
    return Status::Ok;
}

Status PresentTarget(Backend& backend, const rhi::SwapchainImage& image, rhi::SubmissionToken token) noexcept {
    auto* host = static_cast<Gles3Host*>(backend.host);
    if (!host || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image) || !token.MatchesEpoch(image.epoch)) {
        return Status::Stale;
    }
    const auto presented = host->device->Present(backend.chain, image, token);
    if (presented.IsErr()) {
        const Error& error = presented.GetError();
        if (error.code != ErrorCode::InvalidState && error.code != ErrorCode::InvalidArgument &&
            error.code != ErrorCode::InvalidHandle) {
            host->acquired = {};
        }
        return Failure(error);
    }
    host->acquired = {};
    return Status::Ok;
}

Status ReadPixels(Backend& backend, const rhi::SwapchainImage& image, Pixels pixels) noexcept {
    auto* host = static_cast<Gles3Host*>(backend.host);
    if (!host || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image)) {
        return Status::Stale;
    }
    if (!pixels.rgba) {
        return pixels.bytes ? Status::Invalid : Status::Unavailable;
    }
    const uint64_t bytes = uint64_t(host->extent.width) * host->extent.height * 4;
    if (pixels.bytes < bytes) {
        return Status::Capacity;
    }
    const auto read = host->device->ReadTextureRGBA8TopLeft(image.texture, 0, {pixels.rgba, static_cast<size_t>(bytes)});
    return read.IsOk() ? Status::Ok : Failure(read.GetError());
}

bool ConfirmLost(Backend& backend) noexcept {
    const auto* host = static_cast<const Gles3Host*>(backend.host);
    return host && host->device && (host->device->IsLost() || host->device->GetContextInfo().contextLost);
}

} // namespace nova::graphics::detail
