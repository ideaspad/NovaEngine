#include "gles3_device.hpp"

#include "memory/allocator.hpp"
#include "sequence/span.hpp"

extern "C" int nova_gles3_android_probe_entry(void* nativeWindow, unsigned int width, unsigned int height) {
    nova::HeapAllocator heap;
    nova::AllocatorContext alloc = nova::MakeAllocatorContext(heap);
    nova::rhi::gles3::Gles3DeviceDesc desc{};
    desc.nativeWindow = nativeWindow;
    desc.width = width;
    desc.height = height;
    desc.depth = true;
    desc.enableMockDriverForTests = false;

    auto devRes = nova::rhi::gles3::Gles3Device::Create(alloc, desc);
    if (!devRes) {
        return -1;
    }
    auto& dev = *devRes.Value();
    (void)dev.ResizeSurface(width, height);
    (void)dev.SuspendSurface();
    (void)dev.ResumeSurface(nativeWindow, width, height);

    nova::rhi::BufferDesc bdesc{};
    bdesc.usage = nova::rhi::BufferUsage::Vertex | nova::rhi::BufferUsage::CopyDst;
    bdesc.size = 64;
    auto bRes = dev.CreateBuffer(bdesc);
    if (bRes) {
        const nova::rhi::u8 bytes[4] = {1, 2, 3, 4};
        (void)dev.WriteBuffer(bRes.Value(), 0, nova::Span<const nova::rhi::u8>(bytes, 4));
        (void)dev.DestroyBuffer(bRes.Value());
    }
    (void)dev.WaitIdle();
    dev.CollectGarbage();
    return dev.GetContextInfo().supportsEtc2 ? 0 : 1;
}
