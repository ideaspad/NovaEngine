#include <stdint.h>

#include "rhi.hpp"

int main() {
    const nova::rhi::DeviceCaps caps = nova::rhi::NullDevice::NullCaps();
    if (caps.backend != nova::rhi::BackendType::Null) {
        return 1;
    }
    if (nova::rhi::GetFormatCapabilities(nova::rhi::Format::RGBA8Unorm).renderAttachment != true) {
        return 2;
    }
    return 0;
}
