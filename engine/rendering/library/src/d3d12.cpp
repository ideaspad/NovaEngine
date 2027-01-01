#include "graphics_internal.hpp"

#include "backends/d3d12/d3d12_device.hpp"

#if defined(NOVA_GRAPHICS_TESTS)
#include <stdio.h>
#endif

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
#if !defined(NOVA_GRAPHICS_TESTS) || (defined(NOVA_SHIPPING) && NOVA_SHIPPING)
#error Local removal requires the isolated graphics recovery test.
#endif
#endif

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST) || defined(NOVA_DIRECT_PREVIEW_OCCLUSION)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nova::graphics::detail {
namespace {

#if defined(NOVA_GRAPHICS_TESTS)
constexpr bool kValidation = true;
#else
constexpr bool kValidation = false;
#endif

// The window is borrowed. Both the surface and diagnostics must survive the
// device's final queue drain and validation audit, including partial opens.
struct WindowsHost {
    WindowsHost(AllocatorContext alloc, const Surface& target) noexcept
        : allocator(alloc), surface(target.window), extent{target.width, target.height} {}

    ~WindowsHost() noexcept {
        device.Reset();
#if defined(NOVA_GRAPHICS_TESTS)
        if (log.validation) {
            printf("D3D12 adapter=\"%s\" validation=1 presents=%u removed=0x%08lx errors=%u warnings=%u suppressed=%u "
                   "leaks=%u audit=%u allocations=%u heaps=%u\n",
                   log.adapter, log.presents, static_cast<unsigned long>(log.removedReason), log.errors, log.warnings,
                   log.suppressedMessages, log.liveLeaks, static_cast<unsigned>(log.liveAuditComplete), log.allocations,
                   log.memoryBlocks);
        }
#endif
    }

    AllocatorContext allocator;
    rhi::D3D12Surface surface;
    rhi::Extent2D extent;
    rhi::D3D12Diagnostics log{};
    rhi::SwapchainImage acquired{};
    uint64_t shutdownFence = 0;
    Unique<rhi::D3D12Device> device{};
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
    auto* host = static_cast<WindowsHost*>(backend.host);
    return host && host->device->PollShutdown(host->shutdownFence);
}

bool ReadySurface(const WindowsHost& host) noexcept {
    if (!host.extent.width || !host.extent.height) {
        return false;
    }
    const auto size = host.surface.Extent();
    return size.width == host.extent.width && size.height == host.extent.height &&
           host.surface.State() == rhi::SurfaceState::Active;
}

bool OwnsImage(const WindowsHost& host, const rhi::SwapchainImage& image) noexcept {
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
    auto host = MakeUnique<WindowsHost>(allocator, allocator, target);
    if (!host) {
        return Status::Capacity;
    }
#if defined(NOVA_GRAPHICS_DIRECT)
    if (backend.fixedIntegerClient) {
        const auto client = host->surface.Extent();
        if (!client.width || !client.height || target.width % client.width || target.height % client.height ||
            target.width / client.width != target.height / client.height) {
            return Status::Unavailable;
        }
        backend.clientDivisor = target.width / client.width;
        host->extent = client;
    }
#endif
    if (!ReadySurface(*host)) {
        return Status::Unavailable;
    }
    host->device = MakeUnique<rhi::D3D12Device>(allocator, allocator);
    if (!host->device) {
        return Status::Capacity;
    }
    const auto opened = host->device->Open(host->surface, host->log, kValidation);
    if (opened.IsErr()) {
        return Failure(opened.GetError());
    }
    rhi::SwapchainDesc desc{};
    desc.surface = &host->surface;
    desc.width = host->extent.width;
    desc.height = host->extent.height;
    desc.format = rhi::Format::RGBA8Unorm;
    desc.imageCount = 3;
    desc.vsync = false;
    const auto chain = host->device->CreateSwapchain(desc);
    if (chain.IsErr()) {
        return Failure(chain.GetError());
    }
    backend.chain = chain.Value();
    backend.gpu = host->device.Get();
    backend.pollShutdown = PollShutdown;
    backend.adapterVendor = host->log.vendorId;
    backend.adapterDevice = host->log.deviceId;
    backend.host = host.Release();
    return Status::Ok;
}

void CloseBackend(Backend& backend) noexcept {
    auto* host = static_cast<WindowsHost*>(backend.host);
    if (host) {
        // A drained terminal queue needs no second WaitIdle. Whole-device
        // teardown releases the chain and any abandoned image together.
        if (backend.chain && !host->shutdownFence && !host->device->IsLost()) {
            (void)host->device->DestroySwapchain(backend.chain);
        }
        const AllocatorContext allocator = host->allocator;
        host->~WindowsHost();
        (void)allocator.DeallocateRaw(host, sizeof(WindowsHost), alignof(WindowsHost));
    }
    backend = {};
}

Status ResizeTarget(Backend& backend, const Surface& target) noexcept {
#if defined(NOVA_GRAPHICS_DIRECT)
    // A player canvas and its client grid stay paired until the window closes.
    if (backend.fixedIntegerClient) {
        return Status::Unsupported;
    }
#endif
    auto* host = static_cast<WindowsHost*>(backend.host);
    if (!host || !backend.chain || host->device->IsLost() || host->surface.State() != rhi::SurfaceState::Active) {
        return Status::Unavailable;
    }
    const auto extent = host->surface.Extent();
    if (extent.width != target.width || extent.height != target.height) {
        return Status::Unavailable;
    }
    // Reconfigure can release the DXGI buffers before reporting failure.
    // Never hand out the cached image or accept the old extent on that path.
    host->acquired = {};
    host->extent = {0, 0};
    const auto resized = host->device->ReconfigureSwapchain(backend.chain, target.width, target.height);
    if (resized.IsErr()) {
        return Failure(resized.GetError());
    }
    // The client area can change while DXGI waits for the old buffers.
    // Keep the cache invalid until this generation actually fits the window.
    if (host->surface.State() != rhi::SurfaceState::Active) {
        return Status::Unavailable;
    }
    const auto live = host->surface.Extent();
    if (live.width != target.width || live.height != target.height) {
        return Status::Unavailable;
    }
    host->extent = live;
    return Status::Ok;
}

Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    auto* host = static_cast<WindowsHost*>(backend.host);
    if (!host || host->device->IsLost() || !ReadySurface(*host)) {
        return Status::Unavailable;
    }
    // A failed encode has no present token. DXGI still owns the same back
    // buffer, so the next attempt must not acquire a second image.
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
    auto* host = static_cast<WindowsHost*>(backend.host);
    if (!host || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image) || !token.MatchesEpoch(image.epoch)) {
        return Status::Stale;
    }
    const auto presented = host->device->Present(backend.chain, image, token);
    if (presented.IsErr()) {
        const Error& error = presented.GetError();
        // A rejected output token leaves the RHI acquisition in place. A
        // surface change or a DXGI present attempt consumes it.
        if (error.code != ErrorCode::InvalidState && error.code != ErrorCode::InvalidArgument &&
            error.code != ErrorCode::InvalidHandle) {
            host->acquired = {};
        }
#if defined(NOVA_DIRECT_PREVIEW_OCCLUSION)
        // DXGI consumed this image. Only explicit occlusion allows a fresh attempt.
        if (error.code == ErrorCode::SurfaceLost && error.position == static_cast<uint32_t>(DXGI_STATUS_OCCLUDED)) {
            return Status::Pending;
        }
#endif
        return Failure(error);
    }
    host->acquired = {};
    return Status::Ok;
}

Status ReadPixels(Backend& backend, const rhi::SwapchainImage& image, Pixels pixels) noexcept {
    auto* host = static_cast<WindowsHost*>(backend.host);
    if (!host || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (!OwnsImage(*host, image)) {
        return Status::Stale;
    }
    if (!pixels.rgba) {
        return pixels.bytes ? Status::Invalid : Status::Unavailable;
    }
    auto texture = image.texture;
    uint64_t bytes = uint64_t(host->extent.width) * host->extent.height * 4;
#if defined(NOVA_GRAPHICS_DIRECT)
    // The caller always supplies a full logical canvas, even for a reduced client.
    if (backend.clientDivisor > 1) {
        texture = backend.capture.texture;
        bytes *= uint64_t(backend.clientDivisor) * backend.clientDivisor;
    }
#endif
    if (pixels.bytes < bytes) {
        return Status::Capacity;
    }
    const auto read = host->device->Readback(texture, {pixels.rgba, static_cast<size_t>(bytes)});
    return read.IsOk() ? Status::Ok : Failure(read.GetError());
}

bool ConfirmLost(Backend& backend) noexcept {
    const auto* host = static_cast<const WindowsHost*>(backend.host);
    // Wait timeouts can also mark the RHI lost. They do not prove that the
    // device stopped accessing a submission for which Signal failed.
    return host && host->device->IsLost() && host->device->ConfirmRemoval();
}

#if defined(NOVA_GRAPHICS_TESTS) && defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
Status RemoveLocalDevice(Backend& backend) noexcept {
    auto* host = static_cast<WindowsHost*>(backend.host);
    if (!host || host->device.Get() != backend.gpu || host->device->IsLost()) {
        return Status::Unavailable;
    }
    if (host->acquired.valid || !host->log.presents) {
        return Status::Conflict;
    }
    // The test RHI enforces a hidden HWND owned by this process and thread,
    // waits for idle and removes only its own ID3D12Device5.
    const auto removed = host->device->RemoveLocalTestDevice(false);
    if (removed.IsErr()) {
        return Failure(removed.GetError());
    }
    const auto start = GetTickCount64();
    do {
        host->device->Poll();
        if (ConfirmLost(backend)) {
            return Status::Ok;
        }
        Sleep(1);
    } while (GetTickCount64() - start < 2000);
    return Status::Failed;
}
#endif

} // namespace nova::graphics::detail
