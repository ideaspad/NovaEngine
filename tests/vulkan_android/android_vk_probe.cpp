#include "android_vulkan_surface.hpp"

#include "memory/allocator.hpp"

extern "C" int nova_vulkan_android_probe_entry(void* nativeWindow, unsigned int width, unsigned int height) {
    nova::HeapAllocator heap;
    nova::AllocatorContext alloc = nova::MakeAllocatorContext(heap);
    nova::platform::vulkan_android::AndroidVulkanConfig cfg{};
    cfg.nativeWindow = nativeWindow;
    cfg.width = width;
    cfg.height = height;
    cfg.preferSrgb = false;
    cfg.enableMockDriverForTests = false;

    auto res = nova::platform::vulkan_android::AndroidVulkanSurface::Create(alloc, cfg);
    if (!res) {
        return -1;
    }
    auto& s = *res.Value();
    if (!s.Info().isRealAndroidVulkan || s.Info().apiVersion < ((1u << 22) | (3u << 12))) {
        return -2;
    }
    auto render = [&]() {
        auto image = s.AcquireNextSwapchainImage();
        return image && s.PresentSwapchainImage(image.Value()).IsOk();
    };
    if (!render()) {
        return -3;
    }
    if (!s.SuspendSurface() || !s.ResumeSurface(nativeWindow, width, height)) {
        return -4;
    }
    if (!render() || s.Stats().framesPresented != 2 || s.Info().swapchainGeneration != 2) {
        return -5;
    }
    return 0;
}
