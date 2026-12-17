#include "android_vulkan_surface.hpp"

#include "memory/allocator.hpp"

extern "C" int nova_vulkan_android_probe_entry(void* nativeWindow, unsigned int width, unsigned int height) {
    nova::HeapAllocator heap;
    nova::AllocatorContext alloc = nova::MakeAllocatorContext(heap);
    nova::platform::vulkan_android::AndroidVulkanConfig cfg{};
    cfg.nativeWindow = nativeWindow;
    cfg.width = width;
    cfg.height = height;
    cfg.enableMockDriverForTests = false;

    auto res = nova::platform::vulkan_android::AndroidVulkanSurface::Create(alloc, cfg);
    if (!res) {
        return -1;
    }
    auto& s = *res.Value();
    auto img = s.AcquireNextSwapchainImage();
    if (img) {
        (void)s.PresentSwapchainImage(img.Value());
    }
    (void)s.SuspendSurface();
    (void)s.ResumeSurface(nativeWindow, width, height);
    return s.Info().swapchainActive ? 0 : 1;
}
