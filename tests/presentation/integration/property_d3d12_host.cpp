#include "property_d3d12_host.hpp"
#include "d3d12_device.hpp"
#include <stdio.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nova::test::property {

Result<void> ReadPixels(rhi::IDevice& device, rhi::TextureHandle texture, Span<uint8_t> pixels) noexcept {
    // RunOnDevice constructs the concrete device used by the callback.
    return static_cast<rhi::D3D12Device&>(device).Readback(texture, pixels);
}

int RunOnDevice(AllocatorContext alloc, uint32_t width, uint32_t height,
                const char* const* inputs, PropertyRun run) noexcept {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"Presentation properties", WS_POPUP, 0, 0,
                                static_cast<int>(width), static_cast<int>(height),
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return 3;
    rhi::D3D12Surface surface(hwnd);
    rhi::D3D12Diagnostics diag{};
    bool passed = false;
    {
        rhi::D3D12Device device(alloc);
        passed = device.Open(surface, diag, true).IsOk() && run(alloc, device, inputs);
    }
    DestroyWindow(hwnd);
    printf("adapter=%s validation=%u errors=%u warnings=%u leaks=%u\n", diag.adapter, diag.validation ? 1u : 0u,
           diag.errors, diag.warnings, diag.liveLeaks);
    return passed && diag.validation && !diag.errors && !diag.warnings && !diag.liveLeaks ? 0 : 1;
}

} // namespace nova::test::property
