#pragma once

#include "runtime_app.hpp"

namespace nova::test::property {

using PropertyRun = bool (*)(AllocatorContext, rhi::IDevice&, const char* const*) noexcept;

[[nodiscard]] int RunOnDevice(AllocatorContext alloc, uint32_t width, uint32_t height,
                              const char* const* inputs, PropertyRun run) noexcept;
[[nodiscard]] Result<void> ReadPixels(rhi::IDevice& device, rhi::TextureHandle texture,
                                      Span<uint8_t> pixels) noexcept;

} // namespace nova::test::property
