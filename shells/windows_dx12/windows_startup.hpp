#pragma once

#include "runtime_app.hpp"
#include "windows_host.hpp"
#include "windows_manifest_wiring.hpp"

namespace nova::windows {

struct WindowsStartupResult {
    int exitCode = 0;
    const char* stage = nullptr;
    Error error{};
};

// Borrow the host and package on this stack only. The renderer and backend
// are available to the first on_reset, while Ready may require its world.
template<class Bind>
[[nodiscard]] WindowsStartupResult InitializeWindowsPackage(runtime2d::Runtime2DApp& app,
                                                           const runtime2d::ProjectConfig& config,
                                                           const GamePackage& package, WindowsColdStartState& state,
                                                           Bind bind) noexcept {
    struct Context {
        Bind& bindBackend;
        StringView packageDir;
        WindowsColdStartState& cold;
        AllocatorContext allocator;
        int failure = 15;
        const char* stage = "initialize";
    } context{bind, package.packageDir, state, config.allocator};
    const auto mount = [](void* user, runtime2d::Runtime2DApp& runtime) noexcept -> Result<void> {
        auto& ctx = *static_cast<Context*>(user);
        const auto bound = ctx.bindBackend(runtime);
        if (!bound) {
            ctx.failure = 18;
            ctx.stage = "bind_vfx";
            return bound;
        }
        const auto wired = LoadAndWireWindowsPackagePresentation(runtime, ctx.packageDir, ctx.cold, ctx.allocator);
        if (!wired) {
            ctx.failure = 17;
            ctx.stage = "presentation";
        }
        return wired;
    };
    const auto initialized = app.InitializeWithPackage(config, mount, &context);
    if (!initialized)
        return {context.failure, context.stage, initialized.GetError()};
    // A generated Windows package may load a legacy world-relative emitter here.
    if (!package.ready(app))
        return {16, "ready", package.error()};
    return {};
}

} // namespace nova::windows
