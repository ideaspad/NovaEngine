// NovaEngine LIB graphics backend for iOS Metal (ADR-0031: iOS 15.0+, Apple3, MSL 2.4).
// Strictly zero STL (ADR-0012). Main-thread use over a host-owned CAMetalLayer.
// Compilation and runtime verification require macOS/Xcode 27+ and physical iPhoneOS arm64.

#include "graphics_internal.hpp"

#include "backends/metal/metal_device.hpp"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <TargetConditionals.h>

#include <stddef.h>
#include <stdint.h>

#if !TARGET_OS_IOS || TARGET_OS_SIMULATOR
#error "NovaGraphics Metal backend requires iPhoneOS (ADR-0031: iOS 15.0+, arm64, non-simulator)."
#endif

namespace nova::graphics::detail {
namespace {

class IosMetalSurface final : public rhi::ISurface {
public:
    IosMetalSurface(void* nativeLayer, rhi::Extent2D size) noexcept
        : m_layer(nativeLayer), m_extent(size) {}

    [[nodiscard]] rhi::Extent2D Extent() const noexcept override { return m_extent; }
    [[nodiscard]] rhi::SurfaceState State() const noexcept override {
        if (!m_layer) {
            return rhi::SurfaceState::Lost;
        }
        return (m_extent.width && m_extent.height) ? rhi::SurfaceState::Active : rhi::SurfaceState::Minimized;
    }
    // MetalDevice maps logical RGBA8 render targets to the layer's physical BGRA8 drawable.
    [[nodiscard]] rhi::Format PreferredFormat() const noexcept override { return rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}

    void UpdateExtent(rhi::Extent2D size) noexcept { m_extent = size; }
    [[nodiscard]] void* Layer() const noexcept { return m_layer; }

private:
    void* m_layer = nullptr;
    rhi::Extent2D m_extent{};
};

// The CAMetalLayer is borrowed from the iOS host UIView. Both surface and
// diagnostics outlive MetalDevice so ~MetalDevice() can drain safely.
struct MetalHost {
    MetalHost(AllocatorContext alloc, void* layer, rhi::Extent2D size) noexcept
        : allocator(alloc), surface(layer, size), extent(size) {}

    ~MetalHost() noexcept { device.Reset(); }

    AllocatorContext allocator;
    IosMetalSurface surface;
    rhi::Extent2D extent;
    rhi::MetalDiagnostics diagnostics{};
    rhi::SwapchainImage acquired{};
    Unique<rhi::MetalDevice> device{};
    bool shutdownDrained = false;
};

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

bool PollShutdown(Backend& backend) noexcept {
    auto* host = static_cast<MetalHost*>(backend.host);
    if (!host || !host->device) {
        return true;
    }
    if (host->shutdownDrained || host->device->IsLost()) {
        return true;
    }
    @autoreleasepool {
        host->device->Poll();
    }
    if (host->device->IsLost() ||
        host->device->CompletedSubmissionValue() >= host->device->LastSubmittedToken().value) {
        host->shutdownDrained = true;
        return true;
    }
    return false;
}

bool OwnsImage(const MetalHost& host, const rhi::SwapchainImage& image) noexcept {
    const auto& held = host.acquired;
    return held.valid && host.device && rhi::IsValidSwapchainImage(image, host.device->GetEpoch()) &&
           held.epoch == image.epoch && held.imageIndex == image.imageIndex && held.texture == image.texture &&
           held.view == image.view;
}

CAMetalLayer* BorrowMetalLayer(void* nativeWindow) noexcept {
    if (!nativeWindow) {
        return nullptr;
    }
    id rawObject = (__bridge id)nativeWindow;
    if (!rawObject || ![rawObject isKindOfClass:[CAMetalLayer class]]) {
        return nullptr;
    }
    CAMetalLayer* layer = rawObject;
    return layer;
}

void SyncLayerForSurface(CAMetalLayer* layer, uint32_t width, uint32_t height) noexcept {
    if (layer.pixelFormat != MTLPixelFormatBGRA8Unorm) {
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    }
    if (!layer.framebufferOnly) {
        layer.framebufferOnly = YES;
    }
    const CGSize desired = CGSizeMake(static_cast<CGFloat>(width), static_cast<CGFloat>(height));
    if (layer.drawableSize.width != desired.width || layer.drawableSize.height != desired.height) {
        layer.drawableSize = desired;
    }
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
    @autoreleasepool {
        if (![NSThread isMainThread]) {
            return Status::Unavailable;
        }
        CAMetalLayer* layer = BorrowMetalLayer(target.window);
        if (!layer) {
            return Status::Invalid;
        }
        SyncLayerForSurface(layer, target.width, target.height);

        auto host = MakeUnique<MetalHost>(allocator, allocator, target.window, rhi::Extent2D{target.width, target.height});
        if (!host) {
            return Status::Capacity;
        }
        host->device = MakeUnique<rhi::MetalDevice>(allocator, allocator);
        if (!host->device) {
            return Status::Capacity;
        }
        const auto opened = host->device->Open(target.window, host->surface, host->diagnostics);
        if (opened.IsErr()) {
            // Explicit capability rejection (e.g., iOS < 15.0 or GPU < Apple3);
            // never silently substitute OpenGL ES or MoltenVK (ADR-0031).
            return Failure(opened.GetError());
        }

        rhi::SwapchainDesc chainDesc{};
        chainDesc.label = "NovaGraphicsMetal";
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
        backend.adapterVendor = 0u;
        backend.adapterDevice = 0u;
        backend.host = host.Release();
        return Status::Ok;
    }
}

void CloseBackend(Backend& backend) noexcept {
    auto* host = static_cast<MetalHost*>(backend.host);
    if (host) {
        @autoreleasepool {
            if (backend.chain && host->device && !host->acquired.valid && !host->device->IsLost()) {
                (void)host->device->DestroySwapchain(backend.chain);
            }
            const AllocatorContext allocator = host->allocator;
            host->~MetalHost();
            (void)allocator.DeallocateRaw(host, sizeof(MetalHost), alignof(MetalHost));
        }
    }
    backend = {};
}

Status ResizeTarget(Backend& backend, const Surface& target) noexcept {
    auto* host = static_cast<MetalHost*>(backend.host);
    if (!host || !backend.chain || !host->device || host->device->IsLost() || target.canvas || !target.window ||
        target.window != host->surface.Layer() || !target.width || !target.height) {
        return Status::Unavailable;
    }
    @autoreleasepool {
        if (![NSThread isMainThread]) {
            return Status::Unavailable;
        }
        CAMetalLayer* layer = BorrowMetalLayer(target.window);
        if (!layer) {
            return Status::Unavailable;
        }
        const Status released = ReleaseMetalCapture(backend);
        if (released != Status::Ok) {
            return released;
        }
        // Invalidate cached drawable and extent before reconfiguration so a
        // failed resize can never hand out stale swapchain handles.
        host->acquired = {};
        host->extent = {0, 0};
        SyncLayerForSurface(layer, target.width, target.height);

        const auto resized = host->device->ReconfigureSwapchain(backend.chain, target.width, target.height);
        if (resized.IsErr()) {
            return Failure(resized.GetError());
        }
        host->extent = {target.width, target.height};
        host->surface.UpdateExtent(host->extent);
        return Status::Ok;
    }
}

Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    auto* host = static_cast<MetalHost*>(backend.host);
    if (!host || !host->device || host->device->IsLost() || !host->extent.width || !host->extent.height) {
        return Status::Unavailable;
    }
    @autoreleasepool {
        if (![NSThread isMainThread]) {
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
}

Status PresentTarget(Backend& backend, const rhi::SwapchainImage& image, rhi::SubmissionToken token) noexcept {
    auto* host = static_cast<MetalHost*>(backend.host);
    if (!host || !host->device || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image) || !token.MatchesEpoch(image.epoch)) {
        return Status::Stale;
    }
    @autoreleasepool {
        if (![NSThread isMainThread]) {
            return Status::Unavailable;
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
}

Status ReadPixels(Backend& backend, const rhi::SwapchainImage& image, Pixels pixels,
                  rhi::SubmissionToken ticket) noexcept {
    auto* host = static_cast<MetalHost*>(backend.host);
    if (!host || !host->device || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image) || !ticket.MatchesEpoch(image.epoch) ||
        ticket != host->device->LastSubmittedToken()) {
        return Status::Stale;
    }
    if (!pixels.rgba) {
        return pixels.bytes ? Status::Invalid : Status::Unavailable;
    }
    const uint64_t pixelCount = static_cast<uint64_t>(host->extent.width) * host->extent.height;
    if (pixelCount > SIZE_MAX / 4u || pixels.bytes < pixelCount * 4u) {
        return Status::Capacity;
    }
    @autoreleasepool {
        if (![NSThread isMainThread]) {
            return Status::Unavailable;
        }
        // The presentation pass sampled this exact texture. Keep the drawable
        // framebuffer-only and never submit it to MetalDevice::Readback.
        const auto source = backend.capture.texture;
        const auto desc = host->device->GetTextureDesc(source);
        if (desc.IsErr() || desc.Value().extent.width != host->extent.width ||
            desc.Value().extent.height != host->extent.height) {
            return Status::Stale;
        }
        if (source == image.texture || rhi::HasUsage(desc.Value().usage, rhi::TextureUsage::Present) ||
            !rhi::HasUsage(desc.Value().usage, rhi::TextureUsage::CopySrc) ||
            desc.Value().format != rhi::Format::RGBA8Unorm) {
            return Status::Unsupported;
        }
        // A successful blit alone cannot certify an earlier render command.
        // Retire its completion callback and check the exact submission first.
        const auto waited = host->device->WaitIdle();
        if (waited.IsErr()) {
            return Failure(waited.GetError());
        }
        if (!host->device->IsComplete(ticket)) {
            return Status::Unavailable;
        }
        const auto read = host->device->Readback(source, {pixels.rgba, static_cast<size_t>(pixelCount * 4u)});
        return read.IsOk() ? Status::Ok : Failure(read.GetError());
    }
}

bool ConfirmLost(Backend& backend) noexcept {
    const auto* host = static_cast<const MetalHost*>(backend.host);
    return host && host->device && host->device->IsLost();
}

} // namespace nova::graphics::detail
