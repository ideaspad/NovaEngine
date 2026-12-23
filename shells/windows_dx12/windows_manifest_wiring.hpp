#pragma once

// TD-025 formal cold-start manifest wiring for the Windows D3D12 shell.
// Reads build-manifest.json + content/bootstrap.pak + content/presentation/* from the
// delivered package directory, validates SHA-256 digests and Spine/Compute switches,
// mounts the NPAC v1 presentation catalog, and registers project material pipelines
// automatically at cold start and across D3D12 device-loss rebinds.
//
// Strictly zero-STL (ADR-0012).

#include <stdint.h>

#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"
#include "windows_worker_config.hpp"

namespace nova::rhi {
class IDevice;
} // namespace nova::rhi

namespace nova::runtime2d {
class Runtime2DApp;
} // namespace nova::runtime2d

namespace nova::windows {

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
    char resolvedPackageDir[512]{};
    WindowsColdStartMaterialRecord materials[runtime2d::presentation::kDefaultMaterialPipelineSlots]{};

    void Reset() noexcept {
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
        resolvedPackageDir[0] = '\0';
        for (size_t i = 0u; i < runtime2d::presentation::kDefaultMaterialPipelineSlots; ++i) {
            materials[i] = WindowsColdStartMaterialRecord{};
        }
    }
};

// Pre-reads optional runtime.workerThreads from build-manifest.json before JobSystem startup.
// Missing manifest returns defaultPolicy cleanly; corrupt JSON or invalid runtime.workerThreads
// fails closed.
[[nodiscard]] Result<ManifestWorkerThreadConfig> LoadWindowsManifestWorkerConfig(
    StringView explicitPackageDir, AllocatorContext allocator,
    int32_t defaultPolicy = static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Workers2)) noexcept;

// Automatically resolves build-manifest.json (from explicitPackageDir, NOVA_WINDOWS_PACKAGE_DIR,
// executable directory, or current working directory), verifies bootstrap.pak + artifacts + digests,
// applies Spine/Compute profile switches, mounts NPAC catalog, and registers project materials.
// When explicitPackageDir or NOVA_WINDOWS_PACKAGE_DIR is set (or requireManifest=true), a missing
// manifest fails closed.
[[nodiscard]] Result<void> LoadAndWireWindowsPackagePresentation(
    runtime2d::Runtime2DApp& app, StringView explicitPackageDir, WindowsColdStartState& outState,
    AllocatorContext allocator, bool requireManifest = false) noexcept;

// Automatically rebinds all cold-start registered project materials after D3D12 device loss/rebind.
[[nodiscard]] Result<void> RebindWindowsColdStartPresentation(
    runtime2d::Runtime2DApp& app, WindowsColdStartState& state, rhi::IDevice* activeDevice) noexcept;

} // namespace nova::windows
