#pragma once

#include "d3d12_device.hpp"
#include "memory/ownership.hpp"

namespace nova::windows {

// The window outlives this owner. The acquired image survives a busy frame slot,
// but never a successful resize or a device generation change.
class Graphics {
public:
    Graphics(void* window, AllocatorContext allocator, rhi::GraphicsProfile profile, bool validation) noexcept
        : m_surface(window), m_allocator(allocator), m_profile(profile), m_validation(validation) {}
    ~Graphics() { Close(); }
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;

    [[nodiscard]] Result<void> Open() noexcept;
    void Close() noexcept;
    [[nodiscard]] Result<void> Resize(uint32_t width, uint32_t height) noexcept;
    [[nodiscard]] Result<rhi::TextureViewHandle> Acquire() noexcept;
    [[nodiscard]] Result<void> Present(rhi::SubmissionToken token) noexcept;
    [[nodiscard]] rhi::D3D12Device* Device() const noexcept { return m_device.Get(); }
    [[nodiscard]] const rhi::D3D12Diagnostics& Diagnostics() const noexcept { return m_diagnostics; }
    [[nodiscard]] bool ClosedCleanly() const noexcept { return !m_pendingClose && m_clean; }

private:
    rhi::D3D12Surface m_surface;
    AllocatorContext m_allocator;
    rhi::GraphicsProfile m_profile;
    bool m_validation = false;
    bool m_pendingClose = false;
    bool m_clean = true;
    rhi::D3D12Diagnostics m_diagnostics{};
    Unique<rhi::D3D12Device> m_device;
    rhi::SwapchainHandle m_chain{};
    rhi::SwapchainImage m_image{};
};

} // namespace nova::windows
