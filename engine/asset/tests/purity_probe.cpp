#include "asset.hpp"
#include "backends/null/null_device.hpp"

#include <stdio.h>

int main() {
    nova::HeapAllocator heap;
    {
        const auto allocator = heap.Context();
        nova::asset::BundleRuntime runtime(allocator, 1);
        if (runtime.Prepare("{}")) {
            return 1;
        }
        nova::asset::AssetManager assets(allocator, {1, 1, 1});
        nova::rhi::DeviceDesc desc{};
        desc.uploadRingBytes = 64;
        auto device = nova::rhi::NullDevice::Create(allocator, desc);
        if (!device) {
            return 2;
        }
        nova::asset::Hydration visual(allocator, assets);
        if (!visual.Rebuild(*device.Value()) || !visual.Visual() || !device.Value()->WaitIdle()) {
            return 2;
        }
    }
    if (heap.ActiveCount() || heap.ActiveBytes()) {
        return 3;
    }
    puts("NOVA_ASSET_PURITY ok");
    return 0;
}
