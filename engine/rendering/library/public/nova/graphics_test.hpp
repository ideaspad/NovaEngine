#pragma once

#include <nova/graphics.hpp>

// Available only in the separately compiled test archive.
namespace nova::graphics::test {
// Count real upload attempts, starting at one. Zero disarms the fault.
[[nodiscard]] Status RejectUpload(Display&, uint32_t ordinal) noexcept;
// Exercise terminal queue draining without invalidating a physical adapter.
[[nodiscard]] Status QuarantineForStop(Display&) noexcept;
// D3D12 only, idle local test device. Web tests lose the actual canvas context.
[[nodiscard]] Status RemoveLocal(Display&) noexcept;
} // namespace nova::graphics::test
