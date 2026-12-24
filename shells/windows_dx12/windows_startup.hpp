#pragma once

#include <stdio.h>

#include "runtime_app.hpp"
#include "windows_host.hpp"
#include "windows_manifest_wiring.hpp"

namespace nova::windows {

struct WindowsStartupResult {
    int exitCode = 0;
    const char* stage = nullptr;
    Error error{};
};

// Direct manifest-driven startup helper invoking Runtime2DApp::InitializeWithWorkers
// and recording the actual resolved worker thread count in startup diagnostics.
[[nodiscard]] inline Result<runtime2d::RuntimeJobDiagnostics> InitializeWindowsRuntimeWithWorkers(
    runtime2d::Runtime2DApp& app, const runtime2d::ProjectConfig& config,
    const runtime2d::WorkerThreadConfig& workerConfig, WindowsColdStartState* outState = nullptr,
    bool fromManifest = false) noexcept {
    Result<runtime2d::ResolvedWorkerThreadConfig> resolved =
        runtime2d::ResolveWorkerThreadPolicy(workerConfig.policy);
    if (resolved.IsErr()) {
        return resolved.GetError();
    }
    Result<void> initRes = app.InitializeWithWorkers(config, workerConfig);
    if (initRes.IsErr()) {
        return initRes.GetError();
    }
    const runtime2d::RuntimeJobDiagnostics diag = app.QueryJobDiagnostics();
    if (outState != nullptr) {
        outState->workerConfigFromManifest = fromManifest;
        outState->requestedWorkerPolicy = diag.configuredPolicy;
        outState->resolvedWorkerThreads = app.WorkerThreadCount();
        outState->hardwareConcurrency = diag.hardwareConcurrency;
        outState->workerClampedForPlatform = resolved.Value().clampedForPlatform;
    }
    return Result<runtime2d::RuntimeJobDiagnostics>::Success(diag);
}

// Borrow the host and package on this stack only. The renderer and backend
// are available to the first on_reset, while Ready may require its world.
template<class Bind>
[[nodiscard]] WindowsStartupResult InitializeWindowsPackage(runtime2d::Runtime2DApp& app,
                                                           const runtime2d::ProjectConfig& config,
                                                           const GamePackage& package, WindowsColdStartState& state,
                                                           Bind bind) noexcept {
    // Pre-parse optional runtime.workerThreads from build-manifest.json before JobSystem startup
    // so the worker pool launches once with the exact manifest policy (or fails closed on invalid values).
    const int32_t defaultPolicy = static_cast<int32_t>(config.workerThreadCount);
    const Result<ManifestWorkerThreadConfig> manifestWorker =
        LoadWindowsManifestWorkerConfig(package.packageDir, config.allocator, defaultPolicy);
    if (manifestWorker.IsErr()) {
        return {17, "worker_config", manifestWorker.GetError()};
    }

    runtime2d::ProjectConfig effectiveConfig = config;
    effectiveConfig.workerThreadCount = static_cast<uint32_t>(manifestWorker.Value().config.policy);

    struct Context {
        Bind& bindBackend;
        StringView packageDir;
        WindowsColdStartState& cold;
        AllocatorContext allocator;
        int failure = 15;
        const char* stage = "initialize";
    } context{bind, package.packageDir, state, effectiveConfig.allocator};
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
    const auto initialized = app.InitializeWithPackage(effectiveConfig, mount, &context);
    if (!initialized) {
        UnloadWindowsManifestPlugins(state);
        return {context.failure, context.stage, initialized.GetError()};
    }

    const runtime2d::RuntimeJobDiagnostics jobDiag = app.QueryJobDiagnostics();
    state.workerConfigFromManifest = state.workerConfigFromManifest || manifestWorker.Value().hasWorkerThreads;
    state.requestedWorkerPolicy = jobDiag.configuredPolicy;
    state.resolvedWorkerThreads = app.WorkerThreadCount();
    state.hardwareConcurrency = jobDiag.hardwareConcurrency;
    state.workerClampedForPlatform = manifestWorker.Value().resolved.clampedForPlatform;

    // A generated Windows package may load a legacy world-relative emitter here.
    if (!package.ready(app)) {
        UnloadWindowsManifestPlugins(state);
        return {16, "ready", package.error()};
    }
    return {};
}

} // namespace nova::windows
