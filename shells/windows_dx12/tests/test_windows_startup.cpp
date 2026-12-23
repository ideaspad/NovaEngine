#include "../windows_startup.hpp"

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "script_world_api.hpp"

#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::runtime2d;
using namespace nova::windows;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #expr); return false; } } while (false)

struct Script final : IScriptHost2D {
    unsigned binds = 0;
    unsigned resets = 0;
    bool refuseReset = false;
    Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
    Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override { count = 0; return {}; }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
    Result<void> Reset() noexcept override { return {}; }
    uint32_t CurrentVersion() const noexcept override { return 1; }
    uint32_t BindingFailureCount() const noexcept override { return 0; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x575354415254); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override {
        ++resets;
        if (binds != 1 || refuseReset)
            return Error{ErrorCode::InvalidState, "StartupTest", "reset rejected", 41};
        return {};
    }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return {}; }
};

bool Exercise(AllocatorContext allocator) {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto gpu = rhi::NullDevice::Create(allocator, desc);
    CHECK(gpu);
    auto config = MakeUnique<ProjectConfig>(allocator);
    auto cold = MakeUnique<WindowsColdStartState>(allocator);
    CHECK(config && cold);
    static Script script;
    static unsigned ready = 0;
    static bool refuseReady = false;
    Runtime2DApp app;
    config->allocator = allocator;
    config->device = gpu.Value().Get();
    config->scriptHost = &script;
    config->gameId = "win32_startup";
    config->initialSceneName = "arena";
    config->initialLocale = "en-US";
    config->enableUi = false;
    config->headless = false;
    config->workerThreadCount = 0;
    config->simulationMode = SimulationMode::ScriptDriven;
    config->simulationModeExplicit = true;
    config->driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    config->inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    GamePackage package{};
    package.ready = [](Runtime2DApp& live) noexcept {
        ++ready;
        return !refuseReady && live.IsInitialized() && live.ActiveWorldKey() && script.resets == 1;
    };
    package.error = []() noexcept { return Error{ErrorCode::InvalidState, "StartupTest", "ready rejected", 42}; };
    constexpr int scenarios[]{18, 17, 15, 16, 0};
    for (const int expected : scenarios) {
        script.binds = script.resets = ready = 0;
        refuseReady = expected == 16;
        script.refuseReset = expected == 15;
        package.packageDir = expected == 17 ? StringView("missing_nova_startup_package") : StringView{};
        const auto startup = InitializeWindowsPackage(app, *config, package, *cold,
            [&](Runtime2DApp& live) noexcept -> Result<void> {
                ++script.binds;
                if (&live != &app || !live.IsInitialized() || script.resets || ready)
                    return Error{ErrorCode::InternalError, "StartupTest", "wrong mount order"};
                if (expected == 18)
                    return Error{ErrorCode::OutOfCapacity, "StartupTest", "binding failed", 40};
                return live.SetPresentationVfxBackend({});
            });
        CHECK(startup.exitCode == expected && script.binds == 1);
        CHECK(script.resets == static_cast<unsigned>(expected != 17 && expected != 18));
        CHECK(ready == static_cast<unsigned>(expected == 0 || expected == 16));
        CHECK(app.IsInitialized() == (ready != 0));
        if (expected == 18)
            CHECK(startup.error.code == ErrorCode::OutOfCapacity && startup.error.position == 40);
        if (expected == 17)
            CHECK(startup.error.code == ErrorCode::NotFound);
        if (expected == 16)
            CHECK(startup.error.position == 42);
        if (!expected)
            CHECK(startup.error.IsOk() && !cold->manifestLoaded);
        app.Shutdown();
        CHECK(gpu.Value()->WaitIdle() && !gpu.Value()->Stats().liveResources);
    }
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator allocator;
    if (!Exercise(allocator.Context()) || allocator.ActiveBytes() || allocator.ActiveCount())
        return 1;
    printf("Windows package startup passed: bind, missing package, reset, ready, retry\n");
    return 0;
}
