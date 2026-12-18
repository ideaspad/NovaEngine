#pragma once
#include <foundation.hpp>

namespace nova::runtime2d {
struct ProjectConfig;
class Runtime2DApp;
} // namespace nova::runtime2d

namespace nova::native {
[[nodiscard]] StringView Target() noexcept;
[[nodiscard]] StringView Backend() noexcept;
[[nodiscard]] StringView BuildId() noexcept;
[[nodiscard]] Error PackageError() noexcept;
// One owner-thread session. The shell owns allocator, device, input and surface.
// Prepare before Initialize, Ready before the first step. On any failure unwind
// the app first, then Shutdown, before releasing the allocator or retrying.
[[nodiscard]] bool Prepare(runtime2d::ProjectConfig& config) noexcept;
[[nodiscard]] bool Ready(runtime2d::Runtime2DApp& app) noexcept;
void Shutdown() noexcept;
} // namespace nova::native
