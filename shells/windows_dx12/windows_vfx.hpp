#pragma once

#include "d3d12_device.hpp"
#include "presentation/vfx/live_vfx_backend.hpp"

namespace nova::runtime2d {

class WindowsVfxBackend {
public:
    WindowsVfxBackend() noexcept = default;
    WindowsVfxBackend(const WindowsVfxBackend&) = delete;
    WindowsVfxBackend& operator=(const WindowsVfxBackend&) = delete;

    [[nodiscard]] LiveVfxBackend Bind(rhi::D3D12Device& device) noexcept;
    void Shutdown() noexcept;

private:
#if defined(NOVA_TEST_LIVE_VFX)
    friend struct WindowsVfxProbe;
    bool m_failAfterCompute = false;
    LiveVfxDispatch m_observed{};
#endif
    struct Output {
        uint64_t instanceId = 0u;
        uint32_t playGeneration = 0u;
        uint32_t count = 0u;
        uint32_t side = 0u;
        uint64_t deviceGeneration = 0u;
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        rhi::BufferHandle params{};
        rhi::BufferHandle positions{};
        rhi::BufferHandle committed{};
        rhi::BufferHandle candidate{};
        uint32_t historyCapacity = 0u;
        uint64_t lastStep = UINT64_MAX;
    };
    struct Graphics {
        rhi::ShaderModuleHandle vertex{};
        rhi::ShaderModuleHandle pixel{};
        rhi::BindGroupLayoutHandle group{};
        rhi::PipelineLayoutHandle layout{};
        rhi::RenderPipelineHandle pipeline{};
        rhi::BufferHandle vertices{};
        rhi::BufferHandle indices{};
    };

    [[nodiscard]] Result<void> Build(Graphics& next) noexcept;
    void Release(Graphics& current) noexcept;
    void Release(Output& current) noexcept;
    [[nodiscard]] Result<void> Prepare(const LiveVfxDispatch& req) noexcept;
    [[nodiscard]] Result<LiveVfxImage> DispatchDraw(const LiveVfxDispatch& req) noexcept;
    [[nodiscard]] Output* Find(uint64_t id, uint32_t generation) noexcept;
    rhi::D3D12Device* m_device = nullptr;
    Graphics m_graphics{};
    Output m_outputs[16]{};
};

} // namespace nova::runtime2d
