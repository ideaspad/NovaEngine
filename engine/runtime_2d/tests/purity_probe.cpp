// Public header isolation & ABI/layout hygiene probe (ADR-0012):
// Compiles strictly with exceptions and RTTI disabled and verifies zero STL containers/strings/streams,
// zero RmlUi, zero daScript, zero Vulkan/GL/D3D12, and zero OS header leakage from engine/runtime_2d public headers.

#include "input_system_2d.hpp"
#include "renderer_2d.hpp"
#include "runtime2d_types.hpp"
#include "runtime_app.hpp"
#include "runtime_asset_api.hpp"
#include "script_host_2d.hpp"
#include "script_world_api.hpp"
#include "vfx_canvas_output.hpp"

// ----------------------------------------------------------------------------
// Compile-time header-hygiene guards (MUST run before any standard C/C++ support headers)
// ----------------------------------------------------------------------------
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
#error "ADR-0012 / CPP_STYLE: nova_runtime_2d_purity_probe must compile with C++ exceptions disabled"
#endif
#if defined(__cpp_rtti) || defined(_CPPRTTI)
#error "ADR-0012 / CPP_STYLE: nova_runtime_2d_purity_probe must compile with RTTI disabled"
#endif

// Forbidden STL container/string/stream/memory/algorithm/functional header guards across MSVC/libstdc++/libc++.
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR)
#error "ADR-0012 violation: <vector> leaked through Runtime2D public headers"
#endif
#if defined(_STRING_) || defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING)
#error "ADR-0012 violation: <string> leaked through Runtime2D public headers"
#endif
#if defined(_STRING_VIEW_) || defined(_GLIBCXX_STRING_VIEW) || defined(_LIBCPP_STRING_VIEW)
#error "ADR-0012 violation: <string_view> leaked through Runtime2D public headers"
#endif
#if defined(_MAP_) || defined(_GLIBCXX_MAP) || defined(_LIBCPP_MAP)
#error "ADR-0012 violation: <map> leaked through Runtime2D public headers"
#endif
#if defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || defined(_LIBCPP_UNORDERED_MAP)
#error "ADR-0012 violation: <unordered_map> leaked through Runtime2D public headers"
#endif
#if defined(_SET_) || defined(_GLIBCXX_SET) || defined(_LIBCPP_SET)
#error "ADR-0012 violation: <set> leaked through Runtime2D public headers"
#endif
#if defined(_DEQUE_) || defined(_GLIBCXX_DEQUE) || defined(_LIBCPP_DEQUE)
#error "ADR-0012 violation: <deque> leaked through Runtime2D public headers"
#endif
#if defined(_LIST_) || defined(_GLIBCXX_LIST) || defined(_LIBCPP_LIST)
#error "ADR-0012 violation: <list> leaked through Runtime2D public headers"
#endif
#if defined(_IOSTREAM_) || defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM)
#error "ADR-0012 violation: <iostream> leaked through Runtime2D public headers"
#endif
#if defined(_SSTREAM_) || defined(_GLIBCXX_SSTREAM) || defined(_LIBCPP_SSTREAM)
#error "ADR-0012 violation: <sstream> leaked through Runtime2D public headers"
#endif
#if defined(_FSTREAM_) || defined(_GLIBCXX_FSTREAM) || defined(_LIBCPP_FSTREAM)
#error "ADR-0012 violation: <fstream> leaked through Runtime2D public headers"
#endif
#if defined(_MEMORY_) || defined(_GLIBCXX_MEMORY) || defined(_LIBCPP_MEMORY)
#error "ADR-0012 violation: <memory> leaked through Runtime2D public headers"
#endif
#if defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) || defined(_LIBCPP_FUNCTIONAL)
#error "ADR-0012 violation: <functional> leaked through Runtime2D public headers"
#endif
#if defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || defined(_LIBCPP_ALGORITHM)
#error "ADR-0012 violation: <algorithm> leaked through Runtime2D public headers"
#endif
#if defined(_SPAN_) || defined(_GLIBCXX_SPAN) || defined(_LIBCPP_SPAN)
#error "ADR-0012 violation: <span> leaked through Runtime2D public headers"
#endif
#if defined(_OPTIONAL_) || defined(_GLIBCXX_OPTIONAL) || defined(_LIBCPP_OPTIONAL)
#error "ADR-0012 violation: <optional> leaked through Runtime2D public headers"
#endif
#if defined(_VARIANT_) || defined(_GLIBCXX_VARIANT) || defined(_LIBCPP_VARIANT)
#error "ADR-0012 violation: <variant> leaked through Runtime2D public headers"
#endif
#if defined(_REGEX_) || defined(_GLIBCXX_REGEX) || defined(_LIBCPP_REGEX)
#error "ADR-0012 violation: <regex> leaked through Runtime2D public headers"
#endif
#if defined(_FILESYSTEM_) || defined(_GLIBCXX_FILESYSTEM) || defined(_LIBCPP_FILESYSTEM)
#error "ADR-0012 violation: <filesystem> leaked through Runtime2D public headers"
#endif

// Forbidden third-party, graphics-backend, and OS header guards.
#if defined(RMLUI_CORE_CORE_H) || defined(RMLUI_CORE_CONTEXT_H) || defined(RMLUI_CORE_ELEMENT_H)
#error "Boundary violation: RmlUi header leaked through Runtime2D public headers"
#endif
#if defined(DAS_VERSION) || defined(DAS_H) || defined(DAS_AST_H)
#error "Boundary violation: daScript header leaked through Runtime2D public headers"
#endif
#if defined(VULKAN_H_) || defined(VK_VERSION_1_0)
#error "Boundary violation: Vulkan header leaked through Runtime2D public headers"
#endif
#if defined(__gl_h_) || defined(__GL_H__) || defined(GL_ES_VERSION_3_0)
#error "Boundary violation: OpenGL/GLES header leaked through Runtime2D public headers"
#endif
#if defined(__d3d12_h__)
#error "Boundary violation: D3D12 header leaked through Runtime2D public headers"
#endif
#if defined(_WINDOWS_) || defined(WIN32_LEAN_AND_MEAN)
#error "Boundary violation: Win32 OS header leaked through Runtime2D public headers"
#endif
#if defined(_UNISTD_H) || \
    (defined(_PTHREAD_H) && !(defined(_LIBCPP___THREADING_SUPPORT) && defined(_LIBCPP_HAS_THREAD_API_PTHREAD)))
#error "Boundary violation: POSIX OS header leaked through Runtime2D public headers"
#endif

// Language & layout inspection support headers explicitly permitted by ADR-0012 / CPP_STYLE.md.
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace {

using namespace nova::runtime2d;

// ----------------------------------------------------------------------------
// Compile-time ownership, polymorphism, enum-ABI & frozen layout checks
// ----------------------------------------------------------------------------
static_assert(std::is_same_v<Runtime2DConfig, ProjectConfig>);
static_assert(std::is_same_v<Runtime2DSnapshot, RuntimeSnapshot>);

// Resource owners must be non-copyable.
static_assert(!std::is_copy_constructible_v<Runtime2DApp>);
static_assert(!std::is_copy_assignable_v<Runtime2DApp>);
static_assert(!std::is_copy_constructible_v<Renderer2D>);
static_assert(!std::is_copy_assignable_v<Renderer2D>);
static_assert(!std::is_copy_constructible_v<InputSystem2D>);
static_assert(!std::is_copy_assignable_v<InputSystem2D>);
static_assert(!std::is_copy_constructible_v<DasScriptHost2D>);
static_assert(!std::is_copy_assignable_v<DasScriptHost2D>);

// Public polymorphic contracts must have virtual destructors.
static_assert(std::has_virtual_destructor_v<IScriptHost2D>);
static_assert(std::has_virtual_destructor_v<IReadbackProvider>);
static_assert(std::has_virtual_destructor_v<IGameSimulation>);
static_assert(std::has_virtual_destructor_v<IRuntimeHapticsSink>);
static_assert(std::has_virtual_destructor_v<IScriptWorldContext>);

// Frozen enum underlying widths & key wire/ABI discriminants.
static_assert(std::is_same_v<std::underlying_type_t<RuntimeMode>, uint8_t>);
static_assert(static_cast<uint8_t>(RuntimeMode::Runtime2D) == 0u);
static_assert(std::is_same_v<std::underlying_type_t<SimulationMode>, uint8_t>);
static_assert(static_cast<uint8_t>(SimulationMode::DefaultSandbox) == 0u);
static_assert(static_cast<uint8_t>(SimulationMode::ScriptDriven) == 1u);
static_assert(static_cast<uint8_t>(SimulationMode::CustomSimulation) == 2u);
static_assert(static_cast<uint8_t>(SimulationMode::Unspecified) == 3u);
static_assert(std::is_same_v<std::underlying_type_t<DriverSelectionPolicy>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<ResolvedDriverKind>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<SimulationOwnership>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<DriverSelectionStatus>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<InputMappingPolicy>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<RuntimeInputMappingPolicy>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<UiLayerMode>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<HostSuspendReason>, uint32_t>);
static_assert((static_cast<uint32_t>(HostSuspendReason::Blur) &
               static_cast<uint32_t>(HostSuspendReason::Hidden) &
               static_cast<uint32_t>(HostSuspendReason::PageSuspend)) == 0u);
static_assert(std::is_same_v<std::underlying_type_t<RuntimeFrameResultCode>, int32_t>);
static_assert(static_cast<int32_t>(RuntimeFrameResultCode::Failed) == 0);
static_assert(static_cast<int32_t>(RuntimeFrameResultCode::Presented) == 1);
static_assert(static_cast<int32_t>(RuntimeFrameResultCode::FrameSlotBusy) == 2);
static_assert(static_cast<int32_t>(RuntimeFrameResultCode::NoOutput) == 3);
static_assert(std::is_same_v<std::underlying_type_t<WorkerThreadPolicy>, int32_t>);
static_assert(static_cast<int32_t>(WorkerThreadPolicy::Auto) == kMinWorkerThreadPolicy);
static_assert(static_cast<int32_t>(WorkerThreadPolicy::Workers8) == kMaxWorkerThreadCount);
static_assert(std::is_same_v<std::underlying_type_t<RuntimeHitstopPolicy>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<RuntimeFrameTimingMetric>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<RuntimeDisplayOrientation>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<PresentationEffectMode>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<PresentationEffectPlan>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<VisibilityPassTag>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<RenderGraphFaultMode>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<SpriteAssetSourceKind>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<VfxOutputState>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<ScriptLevelReadPhase>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<DevObservationFaultMode>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<ScriptUnifiedOpCode>, uint16_t>);
static_assert(std::is_same_v<std::underlying_type_t<VfxExecutionPath>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<VfxSimSpaceOverride>, uint8_t>);
static_assert(std::is_same_v<std::underlying_type_t<VfxQuadAlignmentMode>, uint8_t>);

// Standard-layout & trivially-copyable value/snapshot/wire structs.
static_assert(std::is_standard_layout_v<ActorState2D> && std::is_trivially_copyable_v<ActorState2D>);
static_assert(std::is_standard_layout_v<ScriptFieldKV> && std::is_trivially_copyable_v<ScriptFieldKV>);
static_assert(std::is_standard_layout_v<WorldSnapshotData> && std::is_trivially_copyable_v<WorldSnapshotData>);
static_assert(std::is_standard_layout_v<ScriptTickInput> && std::is_trivially_copyable_v<ScriptTickInput>);
static_assert(std::is_standard_layout_v<ScriptTickOutput> && std::is_trivially_copyable_v<ScriptTickOutput>);
static_assert(std::is_standard_layout_v<SimulationInput> && std::is_trivially_copyable_v<SimulationInput>);
static_assert(std::is_standard_layout_v<ResolvedDriverBinding> && std::is_trivially_copyable_v<ResolvedDriverBinding>);
static_assert(std::is_standard_layout_v<RenderFrameStats> && std::is_trivially_copyable_v<RenderFrameStats>);
static_assert(std::is_standard_layout_v<RuntimeMemoryReport> && std::is_trivially_copyable_v<RuntimeMemoryReport>);
static_assert(std::is_standard_layout_v<RuntimeSnapshot> && std::is_trivially_copyable_v<RuntimeSnapshot>);
static_assert(std::is_standard_layout_v<ProjectAtlasTile> && std::is_trivially_copyable_v<ProjectAtlasTile>);
static_assert(std::is_standard_layout_v<RuntimeWorldTicket> && std::is_trivially_copyable_v<RuntimeWorldTicket>);
static_assert(std::is_standard_layout_v<VisibilityPassStats> && std::is_trivially_copyable_v<VisibilityPassStats>);
static_assert(std::is_standard_layout_v<RenderStageCostStats> && std::is_trivially_copyable_v<RenderStageCostStats>);
static_assert(std::is_standard_layout_v<ExtractedFrameSnapshotInfo> &&
              std::is_trivially_copyable_v<ExtractedFrameSnapshotInfo>);
static_assert(std::is_standard_layout_v<RenderGraphTelemetry> && std::is_trivially_copyable_v<RenderGraphTelemetry>);
static_assert(std::is_standard_layout_v<AssetTrimReport> && std::is_trivially_copyable_v<AssetTrimReport>);
static_assert(std::is_standard_layout_v<AssetTextureStateInfo> && std::is_trivially_copyable_v<AssetTextureStateInfo>);
static_assert(std::is_standard_layout_v<nova::asset::Nrg1View> && std::is_trivially_copyable_v<nova::asset::Nrg1View>);
static_assert(std::is_standard_layout_v<nova::asset::ReloadTransaction> &&
              std::is_trivially_copyable_v<nova::asset::ReloadTransaction>);
static_assert(std::is_trivially_copyable_v<nova::asset::AssetManager::ResidencyBreakdown>);
static_assert(std::is_copy_constructible_v<nova::asset::ReadLease> &&
              std::is_move_constructible_v<nova::asset::ReadLease>);
static_assert(std::is_standard_layout_v<ShaderWarmupStats> && std::is_trivially_copyable_v<ShaderWarmupStats>);
static_assert(std::is_standard_layout_v<VfxRenderStats> && std::is_trivially_copyable_v<VfxRenderStats>);
static_assert(std::is_standard_layout_v<ActiveSceneEntityInfo> && std::is_trivially_copyable_v<ActiveSceneEntityInfo>);
static_assert(std::is_standard_layout_v<RuntimeAsyncReadTicket> &&
              std::is_trivially_copyable_v<RuntimeAsyncReadTicket>);
static_assert(std::is_standard_layout_v<ScriptLevelReadStatus> && std::is_trivially_copyable_v<ScriptLevelReadStatus>);
static_assert(std::is_standard_layout_v<RuntimeAsyncReadMetrics> &&
              std::is_trivially_copyable_v<RuntimeAsyncReadMetrics>);
static_assert(std::is_standard_layout_v<DevObservationTicket> && std::is_trivially_copyable_v<DevObservationTicket>);
static_assert(std::is_standard_layout_v<DevObservationFrameSummary> &&
              std::is_trivially_copyable_v<DevObservationFrameSummary>);
static_assert(std::is_standard_layout_v<DevObservationStats> && std::is_trivially_copyable_v<DevObservationStats>);
static_assert(std::is_standard_layout_v<ActiveModulesReport> && std::is_trivially_copyable_v<ActiveModulesReport>);
static_assert(std::is_standard_layout_v<RuntimeFrameResult> && std::is_trivially_copyable_v<RuntimeFrameResult>);
static_assert(std::is_standard_layout_v<ExternalViewCacheStats> &&
              std::is_trivially_copyable_v<ExternalViewCacheStats>);
static_assert(std::is_standard_layout_v<RuntimeClockState> && std::is_trivially_copyable_v<RuntimeClockState>);
static_assert(std::is_standard_layout_v<HudBox> && std::is_trivially_copyable_v<HudBox>);
static_assert(std::is_standard_layout_v<HudLayoutInfo> && std::is_trivially_copyable_v<HudLayoutInfo>);
static_assert(std::is_standard_layout_v<WorkerThreadConfig> && std::is_trivially_copyable_v<WorkerThreadConfig>);
static_assert(std::is_standard_layout_v<ResolvedWorkerThreadConfig> &&
              std::is_trivially_copyable_v<ResolvedWorkerThreadConfig>);
static_assert(std::is_standard_layout_v<RuntimeJobDiagnostics> && std::is_trivially_copyable_v<RuntimeJobDiagnostics>);
static_assert(std::is_standard_layout_v<RuntimeFrameTimingSummary> &&
              std::is_trivially_copyable_v<RuntimeFrameTimingSummary>);
static_assert(std::is_standard_layout_v<RuntimeHapticsMotorState> &&
              std::is_trivially_copyable_v<RuntimeHapticsMotorState>);
static_assert(std::is_standard_layout_v<RuntimeHapticsPulseRequest> &&
              std::is_trivially_copyable_v<RuntimeHapticsPulseRequest>);
static_assert(std::is_standard_layout_v<RuntimeDisplayMetricsSnapshot> &&
              std::is_trivially_copyable_v<RuntimeDisplayMetricsSnapshot>);
static_assert(std::is_standard_layout_v<FramePathTelemetry> && std::is_trivially_copyable_v<FramePathTelemetry>);
static_assert(std::is_standard_layout_v<OffscreenCameraConfig> && std::is_trivially_copyable_v<OffscreenCameraConfig>);
static_assert(std::is_standard_layout_v<OffscreenTargetRenderStatus> &&
              std::is_trivially_copyable_v<OffscreenTargetRenderStatus>);
static_assert(std::is_standard_layout_v<OffscreenRecoveryReport> &&
              std::is_trivially_copyable_v<OffscreenRecoveryReport>);
static_assert(std::is_standard_layout_v<OffscreenSlotHitInfo> && std::is_trivially_copyable_v<OffscreenSlotHitInfo>);
static_assert(std::is_standard_layout_v<ScriptFieldDesc> && std::is_trivially_copyable_v<ScriptFieldDesc>);
static_assert(std::is_standard_layout_v<ScriptFieldSchemaDesc> &&
              std::is_trivially_copyable_v<ScriptFieldSchemaDesc>);
static_assert(std::is_standard_layout_v<ScriptEntityUuid> && std::is_trivially_copyable_v<ScriptEntityUuid>);
static_assert(std::is_standard_layout_v<ScriptEntityRef> && std::is_trivially_copyable_v<ScriptEntityRef>);
static_assert(std::is_standard_layout_v<ScriptTransform2D> && std::is_trivially_copyable_v<ScriptTransform2D>);
static_assert(std::is_standard_layout_v<ScriptPresentationCmd> && std::is_trivially_copyable_v<ScriptPresentationCmd>);
static_assert(std::is_standard_layout_v<VfxStretchedBillboardParams> &&
              std::is_trivially_copyable_v<VfxStretchedBillboardParams>);
static_assert(std::is_standard_layout_v<VfxFlipbookParams> && std::is_trivially_copyable_v<VfxFlipbookParams>);
static_assert(std::is_standard_layout_v<VfxFlipbookEvalResult> && std::is_trivially_copyable_v<VfxFlipbookEvalResult>);
static_assert(std::is_standard_layout_v<VfxRuntimeParamOverride> &&
              std::is_trivially_copyable_v<VfxRuntimeParamOverride>);

// Frozen binary/contract field offsets and constants.
static_assert(sizeof(ProjectAtlasTile) == 20u);
static_assert(offsetof(ProjectAtlasTile, index) == 0u);
static_assert(offsetof(ProjectAtlasTile, x) == 4u);
static_assert(offsetof(ProjectAtlasTile, y) == 8u);
static_assert(offsetof(ProjectAtlasTile, width) == 12u);
static_assert(offsetof(ProjectAtlasTile, height) == 16u);

static_assert(kWorldSnapshotSchemaVersion == 2u);
static_assert(kMaxActors == 64u);
static_assert(kMaxScriptFields == 16u);
static_assert(offsetof(WorldSnapshotData, schemaVersion) == 0u);
static_assert(offsetof(WorldSnapshotData, levelId) < offsetof(WorldSnapshotData, gameId));
static_assert(offsetof(WorldSnapshotData, score) < offsetof(WorldSnapshotData, levelProgress));
static_assert(offsetof(WorldSnapshotData, levelProgress) < offsetof(WorldSnapshotData, actionCount));
static_assert(offsetof(WorldSnapshotData, actionCount) < offsetof(WorldSnapshotData, jumpCount));
static_assert(offsetof(WorldSnapshotData, actorCount) < offsetof(WorldSnapshotData, actors));

static_assert(kScriptWorldApiVersion == 1u);
static_assert(kScriptMaxUnifiedOpCode == 64u);
static_assert(kScriptPresentationCmdWireBytes == 104u);
static_assert(!IsValidUnifiedOpCode(0u));
static_assert(IsValidUnifiedOpCode(1u));
static_assert(IsValidUnifiedOpCode(kScriptMaxUnifiedOpCode));
static_assert(!IsValidUnifiedOpCode(kScriptMaxUnifiedOpCode + 1u));
static_assert(VerifyAllUnifiedOpsMapToP01Contract());

// Constexpr contract checks on pure public helpers.
static_assert(InputSystem2D::CombineHostUs(1u, 2u) == ((UINT64_C(1) << 32u) | UINT64_C(2)));
static_assert(HudBox{}.IsEmpty());
static_assert(!HudBox{10, 20, 100, 40}.IsEmpty());
static_assert(HudBox{10, 20, 100, 40}.CenterX() == 60);
static_assert(HudBox{10, 20, 100, 40}.CenterY() == 40);
static_assert(!RuntimeHapticsMotorState{}.IsActive());
static_assert(RuntimeHapticsMotorState{0.5f, 0.0f}.IsActive());
static_assert(!ScriptEntityUuid{}.IsValid());
static_assert(ScriptEntityUuid{0u, 1u}.IsValid());
static_assert(ScriptEntityUuid{0u, 1u}.Before(ScriptEntityUuid{0u, 2u}));
static_assert(ScriptEntityUuid{1u, 9u}.Before(ScriptEntityUuid{2u, 0u}));
static_assert(!ScriptEntityRef{}.IsValid());
static_assert(ScriptEntityRef{1u, 2u}.IsValid());
static_assert(!RuntimeWorldTicket{}.IsValid());
static_assert(RuntimeWorldTicket{1u, 2u, 3u, 0u}.IsValid());
static_assert(!RuntimeAsyncReadTicket{}.IsValid());
static_assert(RuntimeAsyncReadTicket{1u, 2u, 3u, 0u}.IsValid());
static_assert(!DevObservationTicket{}.IsValid());
static_assert(DevObservationTicket{1u, 0u, 0u, 2u, 0u, 0u}.IsValid());

[[nodiscard]] bool VerifyWireAndPolicyContracts() noexcept {
    // Worker-thread policy fail-closed validation.
    if (InspectWorkerThreadPolicy(kMinWorkerThreadPolicy - 1).valid ||
        InspectWorkerThreadPolicy(kMaxWorkerThreadCount + 1).valid ||
        ResolveWorkerThreadPolicy(kMinWorkerThreadPolicy - 1).IsOk() ||
        ResolveWorkerThreadPolicy(kMaxWorkerThreadCount + 1).IsOk()) {
        return false;
    }
    const auto inlinePolicy = ResolveWorkerThreadPolicy(0);
    const auto autoPolicy = ResolveWorkerThreadPolicy(static_cast<int32_t>(WorkerThreadPolicy::Auto));
    if (inlinePolicy.IsErr() || inlinePolicy.Value().resolvedWorkers != 0u || autoPolicy.IsErr()) {
        return false;
    }

    // Presentation wire codec round-trip, -0.0f canonicalization, and fail-closed guards.
    ScriptPresentationCmd cmd{};
    cmd.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
    cmd.flags = 3u;
    cmd.assetGuid = UINT64_C(0x1122334455667788);
    cmd.uuidHigh = 1u;
    cmd.uuidLow = 2u;
    cmd.f0 = -0.0f;
    cmd.f1 = 12.5f;
    cmd.f2 = 1.0f;
    cmd.f3 = 2.0f;

    uint8_t wire[kScriptPresentationCmdWireBytes]{};
    if (!EncodePresentationCmdLe(cmd, wire, sizeof(wire), 0u)) {
        return false;
    }
    ScriptPresentationCmd decoded{};
    if (!DecodePresentationCmdLe(wire, sizeof(wire), 0u, decoded) || decoded.opcode != cmd.opcode ||
        decoded.assetGuid != cmd.assetGuid || decoded.f1 != 12.5f || decoded.f2 != 1.0f || decoded.f3 != 2.0f) {
        return false;
    }
    // Reject truncated buffer, non-zero reserved trailer, and NaN payloads.
    if (EncodePresentationCmdLe(cmd, wire, sizeof(wire) - 1u, 0u) ||
        DecodePresentationCmdLe(wire, sizeof(wire) - 1u, 0u, decoded)) {
        return false;
    }
    wire[kScriptPresentationCmdWireBytes - 1u] = 1u;
    if (DecodePresentationCmdLe(wire, sizeof(wire), 0u, decoded)) {
        return false;
    }

    ScriptPresentationCmd nanCmd = cmd;
    nanCmd.f0 = NAN;
    if (EncodePresentationCmdLe(nanCmd, wire, sizeof(wire), 0u) ||
        !ValidatePresentationCommand(nanCmd, 1u, 0u).HasError()) {
        return false;
    }

    ScriptPresentationCmd badRef = cmd;
    badRef.secondaryLocalRef = 99u;
    if (!ValidatePresentationCommand(badRef, 1u, 0u).HasError()) {
        return false;
    }

    return true;
}

} // namespace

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
    const nova::runtime2d::RuntimeJobDiagnostics jobDiag = app.QueryJobDiagnostics();
    const nova::runtime2d::PresentationAutoMountReport mountRep = app.QueryPresentationAutoMountReport();
    const nova::runtime2d::RuntimeFrameTimingSummary timingRep = app.QueryFrameTimingSummary();
    const nova::runtime2d::RuntimeDisplayMetricsSnapshot dispMetrics = app.QueryDisplayMetrics();
    const nova::runtime2d::FramePathTelemetry framePath = nova::runtime2d::QueryRuntimeFramePathTelemetry(app);
    const nova::runtime2d::OffscreenRecoveryReport offscreenRep =
        nova::runtime2d::QueryRuntimeOffscreenRecoveryReport(app);
    // CORE-04 formal public-header asset residency / reload / trim API link & fail-closed checks.
    const nova::MemoryTrimResult trimRes = nova::runtime2d::TrimRuntime2DHostMemory(app, 0u);
    const nova::asset::AssetManager::ResidencyBreakdown assetBreakdown =
        nova::runtime2d::QueryRuntime2DAssetResidencyBreakdown(app);
    nova::MemoryDomainResidencyReport residencyRep{};
    const bool hasResidency = nova::runtime2d::QueryRuntime2DMemoryResidencyReport(app, residencyRep);
    const nova::Result<void> budgetRes = nova::runtime2d::ConfigureRuntime2DAssetBudget(app, 0u, 0u);
    const nova::Result<void> setTierRes = nova::runtime2d::SetRuntime2DProjectTextureResidencyTier(
        app, 1u, nova::asset::AssetResidencyTier::Pinned);
    const nova::Result<nova::asset::AssetResidencyTier> getTierRes =
        nova::runtime2d::GetRuntime2DProjectTextureResidencyTier(app, 1u);
    const nova::Result<nova::asset::ReadLease> leaseRes = nova::runtime2d::AcquireRuntime2DProjectTextureLease(app, 1u);
    constexpr uint8_t kProbePixel[4] = {1u, 2u, 3u, 255u};
    const nova::Result<nova::asset::ReloadTransaction> beginReloadRes =
        nova::runtime2d::BeginRuntime2DProjectTextureReload(app, 1u, 1u, 1u, {kProbePixel, 4u}, false);
    const nova::asset::ReloadTransaction emptyTx{};
    const nova::Result<nova::asset::AssetVersion> commitReloadRes =
        nova::runtime2d::CommitRuntime2DProjectTextureReload(app, emptyTx);
    const nova::Result<void> rollbackReloadRes = nova::runtime2d::RollbackRuntime2DProjectTextureReload(app, emptyTx);
    constexpr uint8_t kValidNrg1[12] = {'N', 'R', 'G', '1', 1u, 0u, 1u, 0u, 10u, 20u, 30u, 255u};
    const auto decodedNrg1 = nova::asset::DecodeNrg1View({kValidNrg1, sizeof(kValidNrg1)});
    bool nonShippingAssetHooksOk = true;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    constexpr uint8_t kBlobBytes[5] = {'N', 'B', 'L', '1', 1u};
    const nova::Result<void> regCacheRes = nova::runtime2d::RegisterRuntime2DCacheAsset(
        app, nova::asset::AssetKey{99u, nova::asset::AssetType::Blob, 0u}, {kBlobBytes, sizeof(kBlobBytes)});
    const nova::Result<void> pinPoolRes = nova::runtime2d::SetRuntime2DAssetPoolPinned(app, true);
    nonShippingAssetHooksOk = (regCacheRes.Code() == nova::ErrorCode::InvalidState) &&
                              (pinPoolRes.Code() == nova::ErrorCode::InvalidState);
#endif
    nova::TrackedMemorySnapshot memSnap{};
    const bool ok = VerifyWireAndPolicyContracts() && defaultIsExplicit &&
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
                    !entityInfo.alive && (app.PendingUiActionCount() == 0u) && (jobDiag.activeWorkerCount == 0u) &&
                    !mountRep.initialized && (timingRep.sampleCount == 0u) && (dispMetrics.metricsGeneration == 0u) &&
                    !app.IsGameplayHitstopActive() && (app.GameplayTimeScale() == 1.0) &&
                    (app.ActiveGamepadRumbleCount() == 0u) && (framePath.logicalPassCount == 0u) &&
                    offscreenRep.allRecovered && (trimRes.reclaimedBytes == 0u) &&
                    (assetBreakdown.totalResidentBytes == 0u) && !hasResidency &&
                    (budgetRes.Code() == nova::ErrorCode::InvalidState) &&
                    (setTierRes.Code() == nova::ErrorCode::InvalidState) &&
                    (getTierRes.Code() == nova::ErrorCode::InvalidState) &&
                    (leaseRes.Code() == nova::ErrorCode::InvalidState) &&
                    (beginReloadRes.Code() == nova::ErrorCode::InvalidState) &&
                    (commitReloadRes.Code() == nova::ErrorCode::InvalidState) &&
                    (rollbackReloadRes.Code() == nova::ErrorCode::InvalidState) && decodedNrg1.IsOk() &&
                    decodedNrg1.Value().IsValid() && (decodedNrg1.Value().width == 1u) &&
                    (decodedNrg1.Value().height == 1u) && (decodedNrg1.Value().rgbaPixels.Size() == 4u) &&
                    (decodedNrg1.Value().rgbaPixels[0] == 10u) && nonShippingAssetHooksOk;
    return ok ? 0 : 1;
}
