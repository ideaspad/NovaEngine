#pragma once

// TD-025 formal cold-start manifest wiring for the Windows D3D12 shell.
// Reads build-manifest.json + content/bootstrap.pak + content/presentation/* from the
// delivered package directory, validates SHA-256 digests and Spine/Compute switches,
// mounts the NPAC v1 presentation catalog, and registers project material pipelines
// automatically at cold start and across D3D12 device-loss rebinds.
//
// Strictly zero-STL (ADR-0012).

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"
#include "windows_plugin_wiring.hpp"
#include "windows_worker_config.hpp"

namespace nova::rhi {
class IDevice;
} // namespace nova::rhi

namespace nova::runtime2d {
class Runtime2DApp;
} // namespace nova::runtime2d

namespace nova::windows {

struct WindowsManifestUiThemeConfig {
    bool hasUiBlock = false;
    bool hasDefaultTheme = false;
    bool hasThemesJson = false;
    bool hasInlineThemes = false;
    char defaultTheme[64]{};
    char themesJsonPath[256]{};
};

struct WindowsColdStartMaterialRecord {
    bool active = false;
    uint32_t materialSlotId = 0u;
    render::BlendMode2D blendMode = render::BlendMode2D::Alpha;
    bool isMesh = false;
    bool checkVertexLayout = false;
    runtime2d::presentation::LayoutDigest32 vsLayoutSha256{};
    runtime2d::presentation::LayoutDigest32 fsLayoutSha256{};
    runtime2d::presentation::LayoutDigest32 materialLayoutSha256{};
    runtime2d::presentation::LayoutDigest32 vertexLayoutSha256{};
    char materialId[runtime2d::presentation::kMaxMaterialIdBytes]{};
    char passId[runtime2d::presentation::kMaxPassIdBytes]{};
};

struct WindowsColdStartState {
    bool manifestLoaded = false;
    bool catalogMounted = false;
    bool explicitEmptyCatalog = false;
    bool spineEnabled = false;
    bool spineRequired = false;
    bool spineOfficialVendorAdmitted = false;
    bool computeEnabled = false;
    runtime2d::presentation::EffectExecutionMode computeRequestedMode =
        runtime2d::presentation::EffectExecutionMode::Auto;
    runtime2d::presentation::EnhancedComputeDrawMode computeDrawMode =
        runtime2d::presentation::EnhancedComputeDrawMode::None;
    uint32_t catalogRecordCount = 0u;
    uint32_t registeredMaterialCount = 0u;
    uint32_t rebindCount = 0u;
    bool workerConfigFromManifest = false;
    int32_t requestedWorkerPolicy = 0;
    uint32_t resolvedWorkerThreads = 0u;
    uint32_t hardwareConcurrency = 0u;
    bool workerClampedForPlatform = false;
    // Wave 4: UI theme auto-mount diagnostics.
    bool uiThemeConfigured = false;
    bool uiThemeMounted = false;
    char activeUiTheme[64]{};
    char uiThemesJsonPath[256]{};
    // Wave 4: Native DLL plugin manifest loader state & reverse-order shutdown ownership.
    bool pluginManifestPresent = false;
    uint32_t loadedPluginCount = 0u;
    uint32_t unloadedPluginCount = 0u;
    int32_t pluginLastStatus = NOVA_EXT_OK;
    char pluginDiagnostic[kMaxPluginDiagnosticBytes]{};
    AllocatorContext pluginAllocator{};
    WindowsPluginSession* pluginSession = nullptr;
    // Wave 12: PAL DisplayMetricsTransaction (DPI/Safe-Area) & Auto-Mute Haptics diagnostics.
    float dpiScale = 1.0f;
    uint64_t displayMetricsGeneration = 0u;
    uint32_t displayLogicalWidth = 0u;
    uint32_t displayLogicalHeight = 0u;
    uint32_t displayPhysicalWidth = 0u;
    uint32_t displayPhysicalHeight = 0u;
    float safeAreaTop = 0.0f;
    float safeAreaBottom = 0.0f;
    float safeAreaLeft = 0.0f;
    float safeAreaRight = 0.0f;
    bool hapticsMuted = false;
    uint32_t hapticsMuteReasons = 0u;
    uint32_t hapticsConnectedGamepads = 0u;
    uint32_t hapticsActiveRumbles = 0u;
    uint64_t hapticsPulsesAccepted = 0u;
    uint64_t hapticsPulsesClamped = 0u;
    uint64_t hapticsPulsesCanceledByMute = 0u;
    uint64_t hapticsPulsesCanceledByDisconnect = 0u;

    char resolvedPackageDir[512]{};
    WindowsColdStartMaterialRecord materials[runtime2d::presentation::kDefaultMaterialPipelineSlots]{};

    WindowsColdStartState() noexcept = default;
    ~WindowsColdStartState() noexcept { UnloadPlugins(); }
    WindowsColdStartState(const WindowsColdStartState&) = delete;
    WindowsColdStartState& operator=(const WindowsColdStartState&) = delete;
    WindowsColdStartState(WindowsColdStartState&&) = delete;
    WindowsColdStartState& operator=(WindowsColdStartState&&) = delete;

    [[nodiscard]] bool HasLoadedPlugins() const noexcept {
        return pluginSession != nullptr && loadedPluginCount > 0u;
    }

    void UnloadPlugins(WindowsPluginUnloadReport* outReport = nullptr) noexcept {
        WindowsPluginUnloadReport localReport{};
        WindowsPluginUnloadReport* targetReport = outReport != nullptr ? outReport : &localReport;
        if (pluginSession != nullptr) {
            UnloadWindowsPluginSession(pluginSession, pluginAllocator, targetReport);
            if (targetReport->unloadedCount > UINT32_MAX - unloadedPluginCount) {
                unloadedPluginCount = UINT32_MAX;
            } else {
                unloadedPluginCount += targetReport->unloadedCount;
            }
            if (targetReport->failedCount > 0u) {
                pluginLastStatus = NOVA_EXT_ERR_INVALID_STATE;
                plugin_detail::CopyBoundedCstr(pluginDiagnostic, sizeof(pluginDiagnostic),
                                               "plugin unload encountered closed or failed handle");
            }
        } else if (outReport != nullptr) {
            *outReport = WindowsPluginUnloadReport{};
        }
        loadedPluginCount = 0u;
        pluginAllocator = AllocatorContext{};
    }

    void Reset() noexcept {
        UnloadPlugins();
        manifestLoaded = false;
        catalogMounted = false;
        explicitEmptyCatalog = false;
        spineEnabled = false;
        spineRequired = false;
        spineOfficialVendorAdmitted = false;
        computeEnabled = false;
        computeRequestedMode = runtime2d::presentation::EffectExecutionMode::Auto;
        computeDrawMode = runtime2d::presentation::EnhancedComputeDrawMode::None;
        catalogRecordCount = 0u;
        registeredMaterialCount = 0u;
        rebindCount = 0u;
        workerConfigFromManifest = false;
        requestedWorkerPolicy = 0;
        resolvedWorkerThreads = 0u;
        hardwareConcurrency = 0u;
        workerClampedForPlatform = false;
        uiThemeConfigured = false;
        uiThemeMounted = false;
        memset(activeUiTheme, 0, sizeof(activeUiTheme));
        memset(uiThemesJsonPath, 0, sizeof(uiThemesJsonPath));
        pluginManifestPresent = false;
        loadedPluginCount = 0u;
        unloadedPluginCount = 0u;
        pluginLastStatus = NOVA_EXT_OK;
        memset(pluginDiagnostic, 0, sizeof(pluginDiagnostic));
        dpiScale = 1.0f;
        displayMetricsGeneration = 0u;
        displayLogicalWidth = 0u;
        displayLogicalHeight = 0u;
        displayPhysicalWidth = 0u;
        displayPhysicalHeight = 0u;
        safeAreaTop = 0.0f;
        safeAreaBottom = 0.0f;
        safeAreaLeft = 0.0f;
        safeAreaRight = 0.0f;
        hapticsMuted = false;
        hapticsMuteReasons = 0u;
        hapticsConnectedGamepads = 0u;
        hapticsActiveRumbles = 0u;
        hapticsPulsesAccepted = 0u;
        hapticsPulsesClamped = 0u;
        hapticsPulsesCanceledByMute = 0u;
        hapticsPulsesCanceledByDisconnect = 0u;
        memset(resolvedPackageDir, 0, sizeof(resolvedPackageDir));
        for (size_t i = 0u; i < runtime2d::presentation::kDefaultMaterialPipelineSlots; ++i) {
            materials[i] = WindowsColdStartMaterialRecord{};
        }
    }
};

// Validates a UI theme identifier against ^[A-Za-z0-9][A-Za-z0-9._-]{0,62}$ without "..".
[[nodiscard]] bool IsValidWindowsUiThemeId(StringView themeId) noexcept;

// Parses optional `ui.defaultTheme`, `ui.themesJson`, `ui.themes`, and `runtime2d.uiThemesJson`
// / top-level `uiThemesJson` from build-manifest.json or bootstrap.pak (fail-closed on malformed values).
[[nodiscard]] Result<WindowsManifestUiThemeConfig> ParseWindowsManifestUiThemeConfig(
    StringView manifestJson) noexcept;

// Pre-reads optional runtime.workerThreads from build-manifest.json before JobSystem startup.
// Missing manifest returns defaultPolicy cleanly; corrupt JSON or invalid runtime.workerThreads
// fails closed.
[[nodiscard]] Result<ManifestWorkerThreadConfig> LoadWindowsManifestWorkerConfig(
    StringView explicitPackageDir, AllocatorContext allocator,
    int32_t defaultPolicy = static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Workers2)) noexcept;

// Automatically resolves build-manifest.json (from explicitPackageDir, NOVA_WINDOWS_PACKAGE_DIR,
// executable directory, or current working directory), verifies bootstrap.pak + artifacts + digests,
// applies Spine/Compute profile switches, mounts NPAC catalog, registers project materials,
// auto-mounts optional UI theme config, and loads/negotiates optional native `.dll` plugins.
// When explicitPackageDir or NOVA_WINDOWS_PACKAGE_DIR is set (or requireManifest=true), a missing
// manifest fails closed.
[[nodiscard]] Result<void> LoadAndWireWindowsPackagePresentation(
    runtime2d::Runtime2DApp& app, StringView explicitPackageDir, WindowsColdStartState& outState,
    AllocatorContext allocator, bool requireManifest = false) noexcept;

// Cleanly unloads all manifest-loaded native `.dll` plugins in strict reverse order on shutdown.
void UnloadWindowsManifestPlugins(WindowsColdStartState& state,
                                  WindowsPluginUnloadReport* outReport = nullptr) noexcept;

// Automatically rebinds all cold-start registered project materials after D3D12 device loss/rebind.
[[nodiscard]] Result<void> RebindWindowsColdStartPresentation(
    runtime2d::Runtime2DApp& app, WindowsColdStartState& state, rhi::IDevice* activeDevice) noexcept;

} // namespace nova::windows
