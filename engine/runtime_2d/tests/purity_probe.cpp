// Public header isolation probe (ADR-0012):
// Compiles strictly with -fno-exceptions -fno-rtti and verifies zero STL, zero RmlUi,
// zero daScript, zero Vulkan/GL, and zero OS header leakage from engine/runtime_2d public headers.

#include "input_system_2d.hpp"
#include "renderer_2d.hpp"
#include "runtime2d_types.hpp"
#include "runtime_app.hpp"
#include "script_host_2d.hpp"
#include "script_world_api.hpp"

int main() {
    nova::runtime2d::Runtime2DConfig defaultCfg{};
    const bool defaultIsExplicit =
        (defaultCfg.driverPolicy == nova::runtime2d::DriverSelectionPolicy::ExplicitRequired) &&
        (defaultCfg.simulationMode == nova::runtime2d::SimulationMode::Unspecified);

    nova::runtime2d::Runtime2DConfig cfg{};
    cfg.runtimeMode = nova::runtime2d::RuntimeMode::Runtime2D;
    cfg.buildId = nova::StringView("purity-build-01");
    cfg.sessionId = UINT64_C(0x0020000000000001);
    cfg.requireExplicitSessionIdentity = true;
    cfg.inputMappingPolicy = nova::runtime2d::RuntimeInputMappingPolicy::ExplicitRequired;
    cfg.safeAreaPolicy = nova::camera::SafeAreaPolicy::WorldFullBleed_UIInset;
    const nova::runtime2d::ResolvedDriverBinding inspected = nova::runtime2d::InspectDriverSelection(cfg);
    const nova::Result<nova::runtime2d::ResolvedDriverBinding> resolved = nova::runtime2d::ResolveDriverSelection(cfg);
    nova::runtime2d::Runtime2DApp app;
    const nova::runtime2d::ResolvedDriverBinding inactive = app.ActiveDriverBinding();
    const nova::runtime2d::FixedStepFrameReport rep = app.LastFrameReport();
    const nova::runtime2d::RuntimeWorldTicket ticket{};
    const nova::runtime2d::StepBoundaryReloadOps reloadOps{};
    const nova::runtime2d::UiWindowLocaleReloadItem reloadItem{};
    const nova::runtime2d::UiRenderCostStats uiCost = app.LastUiRenderCostStats();
    const nova::runtime2d::HostSuspendReason reason = nova::runtime2d::HostSuspendReason::Blur;
    const nova::runtime2d::ExtractedFrameSnapshotInfo extInfo = app.LastExtractedSnapshot();
    const nova::runtime2d::RenderGraphTelemetry rgTel = app.LastRenderGraphTelemetry();
    const nova::runtime2d::AssetTextureStateInfo assetInfo = app.AssetTextureState();
    const nova::runtime2d::ShaderWarmupStats warmupInfo = app.LastShaderWarmupStats();
    const nova::runtime2d::VfxRenderStats vfxInfo = app.LastVfxRenderStats();
    const nova::runtime2d::VisibilityPassStats fixedVis = app.LastFixedStepVisibilityStats();
    const nova::runtime2d::VisibilityPassStats visualVis = app.LastVisualVisibilityStats();
    const nova::runtime2d::CookedArtifactBlob cookedBlob{};
    const nova::runtime2d::StagedSpriteUploadTicket stagedTicket{};
    const nova::runtime2d::ActiveModulesReport activeMods = app.QueryActiveModules();
    const nova::runtime2d::DevObservationStats obsStats = app.QueryDevObservationStats();
    const nova::runtime2d::RuntimeAsyncReadMetrics asyncMetrics = app.AsyncReadMetrics();
    const nova::runtime2d::ActiveSceneEntityInfo entityInfo{};
    nova::TrackedMemorySnapshot memSnap{};
    const bool ok = defaultIsExplicit &&
                    (inspected.status == nova::runtime2d::DriverSelectionStatus::UndeclaredSimulationMode) &&
                    resolved.IsErr() && (inactive.driverKind == nova::runtime2d::ResolvedDriverKind::None) &&
                    !app.IsInitialized() && !app.IsWorldQuarantined() && !rep.worldQuarantined && !ticket.IsValid() &&
                    (reloadOps.publish == nullptr) && !app.CopyMemorySnapshot(memSnap) && !app.HasRetainedMemory() &&
                    (app.ActiveSessionId() == 0u) && app.ActiveBuildId().IsEmpty() && (app.SurfaceVersion() == 0u) &&
                    (app.PresentFrameId() == 0u) && (uiCost.uiScratchCopyBytes == 0u) &&
                    (app.FailureCapture() == nullptr) && (app.CrashMarker() == nullptr) &&
                    reloadItem.windowId.IsEmpty() && (reason == nova::runtime2d::HostSuspendReason::Blur) &&
                    !extInfo.valid && (rgTel.enabledPassCount == 0u) && (assetInfo.publishedVersion == 0u) &&
                    (warmupInfo.builtinPipelinesRequired == 4u) &&
                    (vfxInfo.outputState == nova::runtime2d::VfxOutputState::Ready) &&
                    (fixedVis.tag == nova::runtime2d::VisibilityPassTag::FixedStepGameplay) &&
                    (visualVis.tag == nova::runtime2d::VisibilityPassTag::FixedStepGameplay) &&
                    (cookedBlob.guid == 0u) && !stagedTicket.IsValid() && (app.ActiveDeviceGeneration() == 0u) &&
                    activeMods.foundation && activeMods.palAsyncReadQueue && !obsStats.active && asyncMetrics.drained &&
                    !entityInfo.alive && (app.PendingUiActionCount() == 0u);
    return ok ? 0 : 1;
}
