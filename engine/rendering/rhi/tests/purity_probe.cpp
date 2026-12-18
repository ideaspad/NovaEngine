#include <stdint.h>

#include "rhi.hpp"

int main() {
#if NOVA_RHI_ENABLE_TEST_HOOKS
    const nova::rhi::DeviceCaps caps = nova::rhi::NullDevice::NullCaps();
    if (caps.backend != nova::rhi::BackendType::Null) {
        return 1;
    }
#else
    const nova::rhi::DeviceCaps caps{};
    if (caps.limits.maxBindGroups == 0u) {
        return 1;
    }
#endif
    if (nova::rhi::GetFormatCapabilities(nova::rhi::Format::RGBA8Unorm).renderAttachment != true) {
        return 2;
    }
    return 0;
}
