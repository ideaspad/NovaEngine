#include "windows_device.hpp"

#include "device/device_factory.hpp"
#include <stdio.h>

namespace nova::windows {

Result<void> Graphics::Open() noexcept {
    if (m_pendingClose || m_device || m_surface.State() != rhi::SurfaceState::Active) {
        return Error{ErrorCode::InvalidState, "Win32", "expected an active window without a device"};
    }
    m_diagnostics = {};
    m_pendingClose = true;
    rhi::DeviceDesc request{};
    request.backend = rhi::BackendType::D3D12;
    // Runtime2D binds independent Texture2D resources, not a texture array.
    // Array-layer counts above one remain unsupported by this backend.
    request.requestedLimits.maxTextureArrayLayers = 1;
    request.enableValidation = m_validation;
    auto create = [this](const rhi::DeviceDesc& desc) noexcept -> Result<Unique<rhi::D3D12Device>> {
        auto device = MakeUnique<rhi::D3D12Device>(m_allocator, m_allocator);
        if (!device) {
            return Error{ErrorCode::OutOfMemory, "Win32", "D3D12 device allocation failed"};
        }
        const auto opened = device->Open(m_surface, m_diagnostics, desc.enableValidation);
        if (!opened) {
            return opened.GetError();
        }
        return std::move(device);
    };
    rhi::RequirementReport report{};
    auto created = rhi::CreateGraphicsDevice<rhi::GraphicsProfile::WindowsD3D12>(m_profile, request, create, &report);
    if (!created) {
        const auto& mismatch = report.mismatch;
        for (uint32_t i = 0; i < mismatch.failedLimitCount; ++i) {
            fprintf(stderr, "windows/D3D12 %s requested=%llu actual=%llu\n", mismatch.failedLimitFields[i],
                    mismatch.failedLimitRequested[i], mismatch.failedLimitActual[i]);
        }
        return created.GetError();
    }
    const rhi::Extent2D extent = m_surface.Extent();
    rhi::SwapchainDesc chain{"Win32", &m_surface, extent.width, extent.height, 3, m_surface.PreferredFormat(), true};
    const auto result = created.Value()->CreateSwapchain(chain);
    if (!result) {
        return result.GetError();
    }
    m_device = std::move(created.Value());
    m_chain = result.Value();
    return Result<void>::Success();
}

void Graphics::Close() noexcept {
    if (!m_pendingClose) {
        return;
    }
    m_pendingClose = false;
    const auto epoch = m_device ? m_device->GetEpoch() : 0u;
    m_image = {};
    bool retired = true;
    if (m_device && !m_device->IsLost()) {
        retired = m_device->DestroySwapchain(m_chain).IsOk();
    }
    m_chain = {};
    m_device.Reset();
    // AuditLiveObjects runs inside the backend destructor. Preserve the verdict
    // when the next Open replaces the per-device diagnostics.
    const auto& log = m_diagnostics;
    const bool clean = retired && !log.errors && !log.warnings && !log.liveLeaks &&
                       !log.allocations && !log.memoryBlocks && !log.suppressedMessages &&
                       !log.computePsoCacheEntries && !log.computeRootSigCacheEntries &&
                       (!m_validation || (epoch && log.validation && log.liveAuditComplete));
    m_clean = m_clean && clean;
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    printf("NOVA_AUDIT {\"epoch\":%u,\"validation\":%d,\"complete\":%d,\"clean\":%d,"
           "\"errors\":%u,\"warnings\":%u,\"leaks\":%u,\"blocks\":%u,\"allocations\":%u,"
           "\"suppressed\":%u,\"presents\":%u,\"reason\":%ld,\"dred\":%d,"
           "\"breadcrumbHr\":%ld,\"pageFaultHr\":%ld}\n",
           static_cast<unsigned>(epoch), log.validation, log.liveAuditComplete, clean, log.errors,
           log.warnings, log.liveLeaks, log.memoryBlocks, log.allocations, log.suppressedMessages,
           log.presents, log.removedReason, log.dredCaptured,
           log.dredAutoBreadcrumbsHr, log.dredPageFaultHr);
    fflush(stdout);
#endif
}

Result<void> Graphics::Resize(uint32_t width, uint32_t height) noexcept {
    if (!m_device || width == 0 || height == 0) {
        return Error{ErrorCode::InvalidState, "Win32", "cannot resize inactive surface"};
    }
    m_image = {};
    return m_device->ReconfigureSwapchain(m_chain, width, height);
}

Result<rhi::TextureViewHandle> Graphics::Acquire() noexcept {
    if (!m_device || m_surface.State() != rhi::SurfaceState::Active) {
        return Error{ErrorCode::SurfaceLost, "Win32", "no active surface"};
    }
    m_device->Poll();
    m_device->CollectGarbage();
    if (!m_image.valid) {
        auto acquired = m_device->AcquireNextImage(m_chain);
        if (!acquired) {
            return acquired.GetError();
        }
        m_image = acquired.Value();
    }
    if (!m_image.valid || !m_image.view.IsValid()) {
        return Error{ErrorCode::SurfaceLost, "Win32", "invalid back buffer"};
    }
    return m_image.view;
}

Result<void> Graphics::Present(rhi::SubmissionToken token) noexcept {
    if (!m_device || !m_image.valid || !token.IsValid() || token.epoch != m_device->GetEpoch()) {
        return Error{ErrorCode::InvalidState, "Win32", "invalid image or submission generation"};
    }
    const auto result = m_device->Present(m_chain, m_image, token);
    m_image = {};
    return result;
}

} // namespace nova::windows
