#pragma once

#include <stddef.h>
#include <stdint.h>

#include "accounting/memory_accounting.hpp"
#include "accounting/tracked_memory_session.hpp"
#include "camera2d_system.hpp"
#include "diagnostics.hpp"
#include "input_system_2d.hpp"
#include "renderer_2d.hpp"
#include "runtime2d_types.hpp"

namespace nova::runtime2d {

struct HudBox {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return width <= 0 || height <= 0; }
    [[nodiscard]] constexpr int32_t CenterX() const noexcept { return x + width / 2; }
    [[nodiscard]] constexpr int32_t CenterY() const noexcept { return y + height / 2; }
};

struct HudLayoutInfo {
    HudBox bar{};
    HudBox title{};
    HudBox level{};
    HudBox score{};
    HudBox status{};
    HudBox actionBtn{};
    HudBox localeBtn{};
    HudBox restartBtn{};
    uint32_t domNodeCount = 0u;
    uint32_t domOverflowCount = 0u;
};

struct Runtime2DAppImpl;

// Single convergence point for runtimeMode / simulationMode / ownership / conflict resolution (C22-01).
// Pure inspection: never allocates memory or mutates caller/runtime state.
[[nodiscard]] ResolvedDriverBinding InspectDriverSelection(const ProjectConfig& config) noexcept;
[[nodiscard]] Result<ResolvedDriverBinding> ResolveDriverSelection(const ProjectConfig& config) noexcept;

// General-purpose 2D game runtime core (P0-2 / P0-3 / P0-4), completely decoupled from sample games.
// Integrates:
//   - nova::EngineApp fixed-step main loop (catchup clamp, pause/resume, focus-lost, configurable JobSystem workers)
//   - nova::input::ActionMap + InputRouter (WASD/Arrows/Jump/Actions/Pointer + anti-sticky-keys)
//   - SceneWorld + Camera2DSystem + VfxSystem + LocalizationServer + RmlUi 6.1 HUD
//   - Graphics2D + CanvasComposer + Batcher2D::SubmitToDevice (zero per-frame WaitIdle) + external PNG loader + RequestReadback()
//   - Transactional daScript execution (P0-02) + nova::diag StructuredLogger/CrashMarker + real per-domain nova::MemoryAccounting
// Public header strictly hides RmlUi, daScript, Vulkan/WebGL2, OS headers, and STL (ADR-0012).
class Runtime2DApp {
public:
    Runtime2DApp() noexcept = default;
    ~Runtime2DApp();
    Runtime2DApp(const Runtime2DApp&) = delete;
    Runtime2DApp& operator=(const Runtime2DApp&) = delete;

    [[nodiscard]] Result<void> Initialize(const ProjectConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    // Unified Kernel fixed-step entry points (driven by Windows/Web/Headless platform shells).
    [[nodiscard]] Result<void> AdvanceFrame(double realDeltaSeconds) noexcept;
    [[nodiscard]] Result<void> AdvanceToMonotonicTime(double nowSeconds) noexcept;
    [[nodiscard]] Result<void> StepFixedTicks(uint32_t count) noexcept;

    // Lifecycle, focus & GPU device-loss recovery controls (REC-13 / WIRE-04 / C05-01).
    void SetPaused(bool paused) noexcept;
    [[nodiscard]] bool IsPaused() const noexcept;
    [[nodiscard]] bool IsManualPaused() const noexcept;
    [[nodiscard]] bool IsHostBlocked() const noexcept;
    [[nodiscard]] bool CanAcceptUiInput() const noexcept;
    [[nodiscard]] bool CanAcceptGameplayInput() const noexcept;
    [[nodiscard]] Result<void> SetSuspendReason(HostSuspendReason reason, bool active,
                                                uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> SetSuspendReasonHiLo(HostSuspendReason reason, bool active, uint32_t hostUsHi,
                                                    uint32_t hostUsLo) noexcept;
    [[nodiscard]] uint64_t LifecycleRevision() const noexcept;
    [[nodiscard]] uint64_t HostSuspendTransitionCount() const noexcept;
    [[nodiscard]] uint64_t HostResumeTransitionCount() const noexcept;
    [[nodiscard]] uint64_t InputReleaseTransitionCount() const noexcept;
    [[nodiscard]] Result<void> OnFocusLost(uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> OnFocusGained(uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] bool IsFocused() const noexcept;
    void OnDeviceLost() noexcept;
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice,
                                            IReadbackProvider* readbackProvider = nullptr) noexcept;
    [[nodiscard]] bool IsDeviceLost() const noexcept;
    void SetReadbackProvider(IReadbackProvider* provider) noexcept;

    // Unified raw input ingestion (routed through InputSystem2D -> nova::input::InputRouter, C14-01).
    [[nodiscard]] Result<void> FeedKey(uint32_t keyCode, bool down, bool repeat = false,
                                       uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                           uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedPointerMove(float logicalX, float logicalY, uint64_t pointerId = 1u,
                                               uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedPointerMoveHiLo(float logicalX, float logicalY, uint64_t pointerId,
                                                   uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedPointerButton(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                 uint64_t pointerId = 1u, uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedPointerButtonHiLo(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                     uint64_t pointerId, uint32_t hostUsHi,
                                                     uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedTouch(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                         uint64_t hostUs = 0u, uint32_t code = 1u) noexcept;
    [[nodiscard]] Result<void> FeedTouchHiLo(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                             uint32_t hostUsHi, uint32_t hostUsLo, uint32_t code = 1u) noexcept;
    [[nodiscard]] Result<void> FeedPointerCancel(uint64_t pointerId, float logicalX, float logicalY,
                                                 uint64_t hostUs = 0u, bool isTouch = false,
                                                 uint32_t code = 0u) noexcept;
    [[nodiscard]] Result<void> FeedPointerCancelHiLo(uint64_t pointerId, float logicalX, float logicalY,
                                                     uint32_t hostUsHi, uint32_t hostUsLo, bool isTouch = false,
                                                     uint32_t code = 0u) noexcept;
    [[nodiscard]] Result<bool> ClickPointer(int32_t x, int32_t y, uint64_t sequence = 0u,
                                            uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<bool> ProcessBackAction(uint64_t sequence = 0u) noexcept;

    // Level / scene / reset controls.
    [[nodiscard]] Result<void> LoadLevel(uint32_t levelId, StringView sceneName) noexcept;
    [[nodiscard]] Result<void> Restart() noexcept;

    // Localization control (joint C13/C15/C16 checked transaction for HUD + UiWindowStack).
    [[nodiscard]] Result<void> SetLocale(StringView localeTag) noexcept;
    [[nodiscard]] Result<void> SetLocaleWithWindowOverrides(
        StringView localeTag, Span<const UiWindowLocaleReloadItem> windowOverrides) noexcept;
    void SetHudLocaleCandidateRmlOverride(StringView rmlUtf8) noexcept;
    void SetHudLastFieldFaultForTest(bool enable) noexcept;
    [[nodiscard]] uint32_t LastLocalePrepareBoundWrites() const noexcept;
    [[nodiscard]] uint64_t LocaleGeneration() const noexcept;
    [[nodiscard]] uint64_t HudLocaleAppliedGeneration() const noexcept;
    [[nodiscard]] uint64_t WindowStackLocaleAppliedGeneration() const noexcept;
    [[nodiscard]] StringView GetLocalizedText(StringView locKey) const noexcept;

    // Rendering, C11 surface/safe-area transactions & on-demand readback controls (normal path: 0 WaitIdle).
    void SetOverrideColorView(rhi::TextureViewHandle view) noexcept;
    [[nodiscard]] Result<void> RenderFrame(rhi::TextureViewHandle overrideColorView = {}) noexcept;
    [[nodiscard]] Result<void> Resize(uint32_t width, uint32_t height, float dpr = 1.0f) noexcept;
    [[nodiscard]] Result<void> UpdateSurface(
        uint32_t width, uint32_t height, float dpr, camera::SafeAreaInsets safeArea,
        camera::SafeAreaPolicy policy = camera::SafeAreaPolicy::WorldFullBleed_UIInset,
        camera::ScaleMode scaleMode = camera::ScaleMode::Expand) noexcept;
    [[nodiscard]] Result<void> SetSafeAreaInsets(camera::SafeAreaInsets safeArea) noexcept;
    [[nodiscard]] uint64_t SurfaceVersion() const noexcept;
    [[nodiscard]] camera::ScreenLayout CurrentScreenLayout() const noexcept;
    [[nodiscard]] Result<Vec2> ScreenToWorld(
        Vec2 hostLogicalPos, camera::CameraSample sample = camera::CameraSample::FixedTick) const noexcept;
    [[nodiscard]] Result<Vec2> HostToUiDesign(Vec2 hostLogicalPos) const noexcept;
    void RequestReadback() noexcept;
    [[nodiscard]] Result<void> ReadbackRGBA8(Span<uint8_t> outRgba) noexcept;
    [[nodiscard]] Result<bool> ConsumePendingReadback(Span<uint8_t> outRgba) noexcept;

    // External sprite texture loading (disk PNG file, PNG byte stream, raw RGBA8, or C12 CookedBundle).
    // Fails explicitly on malformed/truncated/non-PNG or corrupt/incomplete cooked bundle while keeping
    // the previous active texture, version, and lease completely intact (never falls back to bare PNG).
    [[nodiscard]] Result<void> LoadExternalSpriteTexture(const char* pngPath) noexcept;
    [[nodiscard]] Result<void> LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t> pngBytes) noexcept;
    [[nodiscard]] Result<void> LoadExternalSpriteTextureRGBA8(uint32_t width, uint32_t height,
                                                              Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> LoadCookedSpriteBundle(StringView manifestJson, uint64_t rootGuid,
                                                      Span<const CookedArtifactBlob> blobs) noexcept;
    [[nodiscard]] Result<StagedSpriteUploadTicket> StageExternalSpriteUploadRGBA8(
        uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept;
    void AcquireSpriteReaderLease() noexcept;
    void ReleaseSpriteReaderLease() noexcept;
    void ReclaimRetiredTextures() noexcept;
    [[nodiscard]] AssetTextureStateInfo AssetTextureState() const noexcept;

    // C08-01 shader warmup manifest & built-in/project pipeline telemetry.
    [[nodiscard]] Result<void> LoadShaderWarmupManifest(StringView manifestJson,
                                                        Span<const StringView> requiredVariantKeys = {},
                                                        Span<const uint8_t> projectBundleBytes = {},
                                                        bool rejectStaleDiskCache = true) noexcept;
    [[nodiscard]] ShaderWarmupStats LastShaderWarmupStats() const noexcept;

    // Data-driven VFX emitter & multi-emitter effect JSON loading (C18-01 transactional; bad JSON preserves active).
    [[nodiscard]] Result<void> LoadVfxEmitterJson(StringView emitterJsonUtf8) noexcept;
    [[nodiscard]] Result<void> LoadVfxEffectJson(StringView effectJsonUtf8, uint32_t qualityTier = 0u) noexcept;
    [[nodiscard]] uint64_t ActiveVfxEmitterHash() const noexcept;
    [[nodiscard]] StringView ActiveVfxEmitterName() const noexcept;
    [[nodiscard]] VfxRenderStats LastVfxRenderStats() const noexcept;
    [[nodiscard]] Result<void> SetActiveVfxPositionForTest(float x, float y) noexcept;

    // Multi-document UI window stack controls (wraps nova::ui::UiWindowStack with modal input isolation).
    [[nodiscard]] Result<void> PushUiWindow(const UiWindowRequest& request) noexcept;
    [[nodiscard]] Result<void> PushUiWindow(StringView windowId, StringView rmlContent,
                                            UiLayerMode mode = UiLayerMode::Overlay,
                                            StringView styleContent = {}) noexcept;
    [[nodiscard]] Result<void> PopUiWindow() noexcept;
    [[nodiscard]] Result<void> CloseUiWindow(StringView windowId) noexcept;
    [[nodiscard]] uint32_t UiWindowStackDepth() const noexcept;
    [[nodiscard]] bool HasActiveModalUiWindow() const noexcept;
    [[nodiscard]] StringView TopUiWindowId() const noexcept;

    // JobSystem worker thread status, visibility results & explicit deterministic worker dispatch pass.
    [[nodiscard]] uint32_t WorkerThreadCount() const noexcept;
    [[nodiscard]] Result<uint64_t> RunWorkerJobPass(uint32_t itemCount = 32u) noexcept;
    [[nodiscard]] Result<uint64_t> RunWorkerJobPassWithGrain(uint32_t itemCount, uint32_t grain) noexcept;
    void SetVisibilityJobGrain(uint32_t grain) noexcept;
    [[nodiscard]] uint32_t VisibilityJobGrain() const noexcept;
    [[nodiscard]] Result<RuntimeWorldTicket> BeginWorldJobTicket() noexcept;
    [[nodiscard]] Result<void> CompleteWorldJobTicket(const RuntimeWorldTicket& ticket) noexcept;
    [[nodiscard]] uint64_t ActiveWorldKey() const noexcept;
    [[nodiscard]] SimulationMode ActiveSimulationMode() const noexcept;
    [[nodiscard]] ResolvedDriverBinding ActiveDriverBinding() const noexcept;
    [[nodiscard]] Span<const ActorVisibilityResult> LastActorVisibility() const noexcept;
    [[nodiscard]] Span<const ActorVisibilityResult> LastVisualActorVisibility() const noexcept;
    [[nodiscard]] VisibilityPassStats LastFixedStepVisibilityStats() const noexcept;
    [[nodiscard]] VisibilityPassStats LastVisualVisibilityStats() const noexcept;
    [[nodiscard]] ExtractedFrameSnapshotInfo LastExtractedSnapshot() const noexcept;
    [[nodiscard]] RenderStageCostStats LastRenderStageCostStats() const noexcept;
    [[nodiscard]] RenderGraphTelemetry LastRenderGraphTelemetry() const noexcept;
    [[nodiscard]] uint32_t ActiveDeviceGeneration() const noexcept;

    // C22-04 deterministic fault injection hooks for RenderGraph / StageExtract / VFX device rebuild counterexamples.
    void SetRenderGraphFaultModeForTest(RenderGraphFaultMode mode) noexcept;
    void SetExtractFaultForTest(bool failNextExtract) noexcept;
    void SetVfxRebuildFaultForTest(bool failNextRebuild) noexcept;

    // C22-05 / P0-02 / P1-02: Active scene entity handle inspection & pending UI action diagnostics.
    [[nodiscard]] uint32_t QueryActiveSceneEntities(Span<ActiveSceneEntityInfo> outEntities) const noexcept;
    [[nodiscard]] bool IsSceneEntityAlive(uint64_t rawHandle) const noexcept;
    [[nodiscard]] uint32_t PendingUiActionCount() const noexcept;

    // C22-05: Owner-thread PAL AsyncReadQueue integration (retires on world switch & Shutdown).
    [[nodiscard]] Result<RuntimeAsyncReadTicket> SubmitAsyncRead(
        StringView path, uint64_t declaredBytes, void* callbackCtx,
        void (*callbackFn)(void* ctx, RuntimeAsyncReadTicket ticket, ErrorCode err,
                           Span<const uint8_t> bytes) noexcept) noexcept;
    [[nodiscard]] bool CompleteAsyncReadProducerForTest(RuntimeAsyncReadTicket ticket, ErrorCode err,
                                                        Span<const uint8_t> payload) noexcept;
    [[nodiscard]] bool CancelAsyncRead(RuntimeAsyncReadTicket ticket) noexcept;
    void PumpAsyncReads() noexcept;
    [[nodiscard]] RuntimeAsyncReadMetrics AsyncReadMetrics() const noexcept;

    // C22-05: Development-only C24-01 AI Probe observation entry & compiled/active module inventory.
    // Under NOVA_SHIPPING=1 / NOVA_DIAG_SHIPPING=1, AI Probe symbols are completely stripped and
    // Enable/Begin/Complete/Reset return ErrorCode::UnsupportedPlatform.
    [[nodiscard]] ActiveModulesReport QueryActiveModules() const noexcept;
    [[nodiscard]] Result<void> EnableDevObservation(uint64_t bundleDigest = UINT64_C(0xC2205D01)) noexcept;
    void DisableDevObservation() noexcept;
    [[nodiscard]] Result<DevObservationTicket> BeginDevGpuObservation(uint32_t maxWidth = 640u) noexcept;
    [[nodiscard]] Result<DevObservationFrameSummary> CompleteDevGpuObservation(DevObservationTicket ticket) noexcept;
    [[nodiscard]] Result<void> ResetDevObservation(uint64_t seed) noexcept;
    void SetDevObservationFaultForTest(DevObservationFaultMode mode) noexcept;
    [[nodiscard]] DevObservationStats QueryDevObservationStats() const noexcept;

    // Two-phase step-boundary script / extension reload (C20-01 + C21-01 drain order).
    [[nodiscard]] Result<void> ExecuteStepBoundaryReload(const StepBoundaryReloadOps& ops) noexcept;

    // Transactional step / render error, Kernel FrameReport & world quarantine inspection (C04-01 / C22-02).
    [[nodiscard]] StringView LastError() const noexcept;
    void ClearLastError() noexcept;
    [[nodiscard]] FixedStepFrameReport LastFrameReport() const noexcept;
    [[nodiscard]] bool IsWorldQuarantined() const noexcept;
    [[nodiscard]] Error LastRecoveryError() const noexcept;
    [[nodiscard]] uint64_t CommittedStepCount() const noexcept;
    [[nodiscard]] uint64_t RolledBackStepCount() const noexcept;

    // Consistent per-domain memory ledger snapshot & retained-block drain (C02-01).
    [[nodiscard]] bool CopyMemorySnapshot(TrackedMemorySnapshot& out) const noexcept;
    [[nodiscard]] bool DrainRetainedMemory() noexcept;
    [[nodiscard]] bool HasRetainedMemory() const noexcept;

    // Inspection & deterministic verification accessors.
    [[nodiscard]] StringView ActiveBuildId() const noexcept;
    [[nodiscard]] uint64_t ActiveSessionId() const noexcept;
    [[nodiscard]] uint64_t PresentFrameId() const noexcept;
    [[nodiscard]] uint64_t ModalBarrierChangeCount() const noexcept;
    [[nodiscard]] UiRenderCostStats LastUiRenderCostStats() const noexcept;
    [[nodiscard]] WorldSnapshotData ExportWorldSnapshot() const noexcept;
    [[nodiscard]] Result<WorldSnapshotData> TryExportWorldSnapshot() const noexcept;
    [[nodiscard]] Result<void> ApplyWorldSnapshot(const WorldSnapshotData& snapshot) noexcept;
    [[nodiscard]] uint64_t ComputeWorldStateHash() const noexcept;
    [[nodiscard]] RuntimeSnapshot Snapshot() const noexcept;
    [[nodiscard]] HudLayoutInfo QueryHudLayout() const noexcept;
    [[nodiscard]] rhi::TextureHandle ColorTexture() const noexcept;
    [[nodiscard]] const Renderer2D* Renderer() const noexcept;
    [[nodiscard]] const InputSystem2D* Input() const noexcept;
    [[nodiscard]] const diag::StructuredLogger* Logger() const noexcept;
    [[nodiscard]] const diag::FailureCaptureBuffer* FailureCapture() const noexcept;
    [[nodiscard]] const diag::CrashMarkerRecord* CrashMarker() const noexcept;
    [[nodiscard]] const MemoryAccounting* MemoryLedger() const noexcept;

private:
    // Exercise asynchronous stack delivery without exposing UI implementation headers.
    friend Result<uint64_t> BeginWindowForTest(Runtime2DApp&, StringView, StringView) noexcept;
    friend Result<void> CompleteWindowForTest(Runtime2DApp&, uint64_t) noexcept;
    friend bool WindowPreparingForTest(Runtime2DApp&, StringView) noexcept;

    AllocatorContext m_allocator{};
    Runtime2DAppImpl* m_impl = nullptr;
    // Outer-owner retention if parent DeallocateRaw rejects freeing Runtime2DAppImpl after destruction (C02-01).
    void* m_retainedImplStorage = nullptr;
    size_t m_retainedImplBytes = 0u;
    size_t m_retainedImplAlign = 0u;
};

} // namespace nova::runtime2d
