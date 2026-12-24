#pragma once

#include <stddef.h>
#include <stdint.h>

#include "accounting/memory_accounting.hpp"
#include "accounting/tracked_memory_session.hpp"
#include "camera2d_system.hpp"
#include "diagnostics.hpp"
#include "input_system_2d.hpp"
#include "presentation/vfx/live_vfx_backend.hpp"
#include "renderer_2d.hpp"
#include "runtime2d_types.hpp"

namespace nova::diag {
class FrameProfiler;
class TelemetryCollector;
}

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

// Formal TD-025 + TD-019 runtime presentation auto-mounting, capability passthrough,
// validation hooks, and custom project material shader pipeline registration types.
// Pure Foundation ABI: zero STL, RmlUi, daScript, shader_package, or Spine header leaks (ADR-0012).
enum class PresentationEffectMode : uint8_t {
    Auto = 0u,
    CpuOnly = 1u,
    ForceGpu = 2u,
};

enum class PresentationEffectPlan : uint8_t {
    Rejected = 0u,
    CpuReference = 1u,
    AnalyticGpu = 2u,
    ComputeGpu = 3u,
};

struct PresentationValidationCallbacks {
    uint32_t maxTextureDimension = 4096u;
    void* spineContext = nullptr;
    Result<void> (*validateSpine)(void* context, uint16_t bodyVersion, Span<const uint8_t> spn1Body) noexcept = nullptr;
    void* materialContext = nullptr;
    Result<void> (*validateMaterial)(void* context, uint16_t bodyVersion, Span<const uint8_t> body) noexcept = nullptr;
    void* meshContext = nullptr;
    Result<void> (*validateMesh)(void* context, uint16_t bodyVersion, Span<const uint8_t> body) noexcept = nullptr;
    void* effectContext = nullptr;
    Result<void> (*validateEffect)(void* context, uint16_t bodyVersion, Span<const uint8_t> body) noexcept = nullptr;
};

struct PresentationNamedShaderBundle {
    StringView bundlePath{};
    Span<const uint8_t> bytes{};
};

struct ProjectMaterialMountSpec {
    // 0 => auto-assign deterministic slot (1..128) in canonical sorted order; non-zero => explicit slot ID.
    uint32_t materialSlotId = 0u;
    StringView materialId{};
    StringView passId{};
    StringView sceneId{};
    // 0 => select highest legal slot count k fitting active device limits; non-zero => exact slotCountK.
    uint32_t slotCountK = 0u;
    // Optional expected 64-char hex SHA-256 layout digests from build-manifest.json (empty => unchecked).
    StringView expectedVsLayoutSha256Hex{};
    StringView expectedFsLayoutSha256Hex{};
    StringView expectedMaterialLayoutSha256Hex{};
    StringView expectedMappingSha256Hex{};
    StringView expectedVertexLayoutSha256Hex{};
    // Optional per-material constant block (<= 256B).
    Span<const uint8_t> constantBytes{};
};

struct PresentationAutoMountRequest {
    // Capability & profile switches passed through from build-manifest.json / formal host (TD-025).
    bool explicitEmptyCatalog = false;
    bool enableSpine = false;
    bool enableCompute = false;

    // Optional expected 64-char hex SHA-256 contract digests verified before catalog activation.
    StringView expectedApiSchemaSha256Hex{};
    StringView expectedShaderPackageSha256Hex{};
    StringView expectedOpTableSha256Hex{};

    // Exported presentation catalog (NPAC v1) + payload bytes.
    bool mountCatalog = true;
    Span<const uint8_t> catalogBytes{};
    Span<const uint8_t> payloadBytes{};

    // Exported Shader Package v2 (pso_prewarm.json) + NVSH bundle(s) for TD-019 project material pipelines.
    Span<const uint8_t> shaderManifestV2Bytes{};
    Span<const uint8_t> singleShaderBundleBytes{};
    Span<const PresentationNamedShaderBundle> shaderBundles{};

    // Optional explicit project material slot specs; when empty and autoDiscoverProjectMaterials == true,
    // all source=="project" uses in shaderManifestV2Bytes are registered automatically in sorted order.
    Span<const ProjectMaterialMountSpec> projectMaterials{};
    bool autoDiscoverProjectMaterials = true;
    StringView activeSceneId{};

    // Validation hooks (e.g. P03 Spine validator when enableSpine == true).
    PresentationValidationCallbacks validation{};
    PresentationEffectMode defaultEffectMode = PresentationEffectMode::Auto;
    bool requireOfficialSpineVendor = false;
};

struct PresentationAutoMountReport {
    bool initialized = false;
    bool catalogMounted = false;
    bool explicitEmptyCatalog = false;
    bool spineEnabled = false;
    bool computeEnabled = false;
    bool hasSpineValidator = false;
    uint64_t catalogMountEpoch = 0u;
    uint32_t catalogRecordCount = 0u;
    uint32_t decodedNef1Count = 0u;
    uint32_t decodedSpriteMapCount = 0u;
    uint32_t activeMaterialCount = 0u;
    uint32_t staleMaterialCount = 0u;
    uint32_t autoManagedMaterialCount = 0u;
    uint32_t autoReboundMaterialCount = 0u;
    uint32_t rejectedCatalogMountCount = 0u;
    uint32_t rejectedMaterialMountCount = 0u;
    uint32_t deviceGeneration = 0u;
};

// Explicit validated worker-thread policy for Runtime2D startup and reconfiguration (C03 / C22).
// Pure Foundation ABI: zero STL, JobSystem, or OS header leaks (ADR-0012).
// - Auto (-1): hardware_concurrency - 1 capped at 8 on native; always clamped to 0 on Emscripten/WASM.
// - InlineZero (0): single-threaded inline execution (0 worker threads).
// - Explicit 1..8: requested worker count clamped to min(requested, hardware_concurrency - 1, 8) on native,
//   and always 0 on Emscripten/WASM.
// Values < -1 or > 8 are rejected with ErrorCode::InvalidArgument.
enum class WorkerThreadPolicy : int32_t {
    Auto = -1,
    InlineZero = 0,
    Workers1 = 1,
    Workers2 = 2,
    Workers3 = 3,
    Workers4 = 4,
    Workers5 = 5,
    Workers6 = 6,
    Workers7 = 7,
    Workers8 = 8,
};

inline constexpr int32_t kMinWorkerThreadPolicy = -1;
inline constexpr int32_t kMaxWorkerThreadCount = 8;
inline constexpr uint32_t kWorkerThreadsAuto = UINT32_MAX;

struct WorkerThreadConfig {
    int32_t policy = static_cast<int32_t>(WorkerThreadPolicy::Auto);
    uint32_t visibilityChunkSize = 64u;
    uint32_t transformChunkSize = 64u;
};

struct ResolvedWorkerThreadConfig {
    int32_t requestedPolicy = 0;
    uint32_t hardwareConcurrency = 0u;
    uint32_t resolvedWorkers = 0u;
    bool clampedForPlatform = false;
    bool valid = false;
};

// Pure inspection/validation of worker-thread policy (zero allocation, zero state mutation).
[[nodiscard]] ResolvedWorkerThreadConfig InspectWorkerThreadPolicy(int32_t policy) noexcept;
[[nodiscard]] Result<ResolvedWorkerThreadConfig> ResolveWorkerThreadPolicy(int32_t policy) noexcept;

// Per-actor world transform & bounds candidate computed via JobSystem::ParallelForRange
// before visibility culling and consumed by subsequent simulation/render stages (C03 / C22).
struct ActorTransformCandidate {
    uint64_t entityHandle = 0u;
    uint32_t actorIndex = 0u;
    Transform2D resolvedWorld = Transform2D::Identity();
    Rect2 worldBounds{};
    float width = 0.0f;
    float height = 0.0f;
    uint32_t boundsHash = 0u;
    bool active = false;
};

// Cumulative JobSystem & parallel simulation diagnostics reported by Runtime2D (C03 / C22).
struct RuntimeJobDiagnostics {
    int32_t configuredPolicy = 0;
    uint32_t activeWorkerCount = 0u;
    uint32_t hardwareConcurrency = 0u;
    uint32_t visibilityChunkSize = 64u;
    uint32_t transformChunkSize = 64u;
    uint64_t claimed = 0u;
    uint64_t returned = 0u;
    uint64_t stolen = 0u;
    uint32_t queuePeak = 0u;
    uint64_t waves = 0u;
    uint64_t sleeps = 0u;
    uint64_t wakes = 0u;
    uint64_t emptyWakes = 0u;
    uint64_t staleTicketsRejected = 0u;
    uint64_t transformPassesCommitted = 0u;
    uint64_t visibilityPassesCommitted = 0u;
    uint64_t lastTransformHash = 0u;
    uint64_t lastVisibilityHash = 0u;
};

// Wave 12: Gameplay hitstop/time-scale, 120-frame timing ring summary, gamepad haptics, and
// transactional display metrics (pure Foundation ABI; zero STL, Kernel, or PAL header leaks).
enum class RuntimeHitstopPolicy : uint8_t {
    ExtendMax = 0u,
    AccumulateClamped = 1u,
    Replace = 2u,
};

enum class RuntimeFrameTimingMetric : uint8_t {
    Total = 0u,
    Sim = 1u,
    Render = 2u,
};

struct RuntimeFrameTimingSummary {
    uint64_t p50Us = 0u;
    uint64_t p95Us = 0u;
    uint64_t p99Us = 0u;
    uint64_t maxUs = 0u;
    double meanUs = 0.0;
    uint32_t sampleCount = 0u;
    uint32_t capacity = 120u;
    uint64_t totalRecorded = 0u;
    uint32_t hitstopFrameCount = 0u;
};

inline constexpr uint32_t kMaxRuntimeGamepadSlots = 4u;
inline constexpr uint32_t kMaxRuntimeHapticsDurationMs = 5000u;

struct RuntimeHapticsMotorState {
    float lowFreqMotor = 0.0f;
    float highFreqMotor = 0.0f;

    [[nodiscard]] constexpr bool IsActive() const noexcept {
        return lowFreqMotor > 0.0f || highFreqMotor > 0.0f;
    }

    [[nodiscard]] constexpr bool operator==(const RuntimeHapticsMotorState&) const noexcept = default;
};

struct RuntimeHapticsPulseRequest {
    uint32_t slotIndex = 0u;
    float lowFreqMotor = 0.0f;
    float highFreqMotor = 0.0f;
    uint32_t durationMs = 0u;
    uint64_t expectedGeneration = 0u;
};

struct IRuntimeHapticsSink {
    virtual ~IRuntimeHapticsSink() = default;
    virtual void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                                 RuntimeHapticsMotorState motors) noexcept = 0;
};

enum class RuntimeDisplayOrientation : uint8_t {
    Unknown = 0u,
    Portrait = 1u,
    PortraitUpsideDown = 2u,
    LandscapeLeft = 3u,
    LandscapeRight = 4u,
};

struct RuntimeDisplayMetricsSnapshot {
    uint32_t logicalWidth = 0u;
    uint32_t logicalHeight = 0u;
    uint32_t physicalWidth = 0u;
    uint32_t physicalHeight = 0u;
    float dpiScale = 1.0f;
    camera::SafeAreaInsets safeArea{};
    RuntimeDisplayOrientation orientation = RuntimeDisplayOrientation::Unknown;
    uint32_t displayId = 0u;
    uint64_t metricsGeneration = 0u;

    [[nodiscard]] constexpr float SafeViewportWidth() const noexcept {
        return static_cast<float>(logicalWidth) - safeArea.left - safeArea.right;
    }

    [[nodiscard]] constexpr float SafeViewportHeight() const noexcept {
        return static_cast<float>(logicalHeight) - safeArea.top - safeArea.bottom;
    }

    [[nodiscard]] constexpr bool operator==(const RuntimeDisplayMetricsSnapshot& rhs) const noexcept {
        return logicalWidth == rhs.logicalWidth && logicalHeight == rhs.logicalHeight &&
               physicalWidth == rhs.physicalWidth && physicalHeight == rhs.physicalHeight &&
               dpiScale == rhs.dpiScale && safeArea.top == rhs.safeArea.top &&
               safeArea.bottom == rhs.safeArea.bottom && safeArea.left == rhs.safeArea.left &&
               safeArea.right == rhs.safeArea.right && orientation == rhs.orientation &&
               displayId == rhs.displayId && metricsGeneration == rhs.metricsGeneration;
    }
};

struct Runtime2DAppImpl;

// Single convergence point for runtimeMode / simulationMode / ownership / conflict resolution (C22-01).
// Pure inspection: never allocates memory or mutates caller/runtime state.
[[nodiscard]] ResolvedDriverBinding InspectDriverSelection(const ProjectConfig& config) noexcept;
[[nodiscard]] Result<ResolvedDriverBinding> ResolveDriverSelection(const ProjectConfig& config) noexcept;


#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
// Snapshot of the resolved sprite binding. Handles are observations, never owned by the caller.
struct ProjectTextureSnapshot {
    rhi::TextureHandle texture{};
    uint64_t contentVersion = 0u;
    uint64_t deviceEpoch = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    bool premultiplied = false;
};

// Read-only copy of the presentation draw request. No engine-owned pointers escape.
struct PresentationSpriteSnapshot {
    uint64_t world = 0u;
    uint64_t entityHandle = 0u;
    uint64_t commitVersion = 0u;
    uint64_t textureGuid = 0u;
    Transform2D worldTransform{};
    uint32_t colorRgba = 0u;
    bool visible = false;
    bool flipX = false;
    bool flipY = false;
    // The visible draw is still using a prior transform while the scene has advanced.
    bool holdingPreviousTransform = false;
};
#endif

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
    // Explicit startup with validated worker-thread policy and parallel chunk sizes (C03 / C22).
    // Rejects invalid policy/chunk sizes or non-waitable callers without disturbing an existing session.
    [[nodiscard]] Result<void> InitializeWithWorkers(const ProjectConfig& config,
                                                     const WorkerThreadConfig& workerConfig) noexcept;
    // Called synchronously, once, after device/kernel publication and before
    // the initial script reset. Only register resources and bind backends here.
    // The context is borrowed for the call. Failure unwinds the whole startup.
    // A null hook preserves the ordinary Initialize sequence.
    using PackageMount = Result<void> (*)(void* context, Runtime2DApp& app) noexcept;
    [[nodiscard]] Result<void> InitializeWithPackage(const ProjectConfig& config, PackageMount mount,
                                                     void* context) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    // Unified Kernel fixed-step entry points (driven by Windows/Web/Headless platform shells).
    [[nodiscard]] Result<void> AdvanceFrame(double realDeltaSeconds) noexcept;
    [[nodiscard]] Result<void> AdvanceToMonotonicTime(double nowSeconds) noexcept;
    [[nodiscard]] Result<void> StepFixedTicks(uint32_t count) noexcept;
    // Formal G13 -> G15 frame result protocol (RUNTIME_INTEGRATION.md: 0=Failed, 1=Presented, 2=Busy, 3=NoOutput).
    [[nodiscard]] RuntimeFrameResultCode AdvanceFrameWithResult(double realDeltaSeconds) noexcept;
    [[nodiscard]] RuntimeFrameResultCode RenderFrameWithResult(rhi::TextureViewHandle overrideColorView = {}) noexcept;
    [[nodiscard]] RuntimeFrameResult LastFrameResult() const noexcept;
    // Valid only for a completed frame on the current world, device and surface.
    [[nodiscard]] rhi::SubmissionToken LastSubmissionToken() const noexcept;
    struct SubmittedUiLayout {
        uint64_t layoutRevision = 0u;
        uint64_t documentVersion = 0u;
    };
    // Revisions are latched during extraction for the main submission. Zero
    // means no UI on the frame or no completed frame in the current world.
    [[nodiscard]] SubmittedUiLayout LastSubmittedUiLayout() const noexcept;
    // Four clock domains (RFC-0012 Pillar 1 / WP-02 / WP-11): fixedDt, visualDt, uiUnscaledDt, interpolationAlpha.
    [[nodiscard]] RuntimeClockState CurrentClockState() const noexcept;
    [[nodiscard]] float InterpolationAlpha() const noexcept;

    // Wave 12: Gameplay hitstop, slow-mo/fast-forward time-scale & 120-frame timing percentile summary
    // (backed by KernelTimeScaleController & FrameTimingRing; preserves ABI & zero leaks).
    [[nodiscard]] Result<void> SetGameplayTimeScale(double scale) noexcept;
    [[nodiscard]] Result<void> TriggerGameplayHitstop(
        double unscaledDurationSec, RuntimeHitstopPolicy policy = RuntimeHitstopPolicy::ExtendMax) noexcept;
    void ClearGameplayHitstop() noexcept;
    [[nodiscard]] double GameplayTimeScale() const noexcept;
    [[nodiscard]] bool IsGameplayHitstopActive() const noexcept;
    [[nodiscard]] double GameplayHitstopRemainingSeconds() const noexcept;
    [[nodiscard]] RuntimeFrameTimingSummary QueryFrameTimingSummary(
        RuntimeFrameTimingMetric metric = RuntimeFrameTimingMetric::Total) const noexcept;
    void ResetFrameTiming() noexcept;

    // Wave 12: Gamepad haptics & transactional display metrics (backed by PalHapticsController &
    // DisplayMetricsTransaction; automatically mutes active haptics on pause/focus-lost/background/disconnect/Shutdown).
    [[nodiscard]] Result<uint64_t> SyncGamepadConnection(uint32_t slotIndex, bool connected,
                                                         uint64_t hostDeviceId = 0u,
                                                         bool hapticsSupported = true) noexcept;
    [[nodiscard]] Result<void> TriggerGamepadHaptics(const RuntimeHapticsPulseRequest& request) noexcept;
    [[nodiscard]] Result<void> TriggerGamepadHaptics(uint32_t slotIndex, float lowFreqMotor, float highFreqMotor,
                                                     uint32_t durationMs, uint64_t expectedGeneration = 0u) noexcept;
    [[nodiscard]] Result<void> CancelGamepadHaptics(uint32_t slotIndex) noexcept;
    void CancelAllGamepadHaptics() noexcept;
    void AttachHapticsSink(IRuntimeHapticsSink* sink) noexcept;
    [[nodiscard]] bool IsGamepadHapticsMuted() const noexcept;
    [[nodiscard]] uint32_t ActiveGamepadRumbleCount() const noexcept;
    [[nodiscard]] RuntimeHapticsMotorState QueryGamepadHapticsMotors(uint32_t slotIndex) const noexcept;

    [[nodiscard]] RuntimeDisplayMetricsSnapshot QueryDisplayMetrics() const noexcept;
    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(const RuntimeDisplayMetricsSnapshot& candidate) noexcept;
    [[nodiscard]] Result<RuntimeDisplayMetricsSnapshot> CommitDisplayMetrics(bool applyToSurface = true) noexcept;
    bool RollbackDisplayMetrics() noexcept;
    [[nodiscard]] size_t StagedDisplayMetricsCount() const noexcept;
    [[nodiscard]] Result<RuntimeDisplayMetricsSnapshot> StageAndCommitDisplayMetrics(
        const RuntimeDisplayMetricsSnapshot& candidate, bool applyToSurface = true) noexcept;

    // Lifecycle, focus & GPU device-loss recovery controls (REC-13 / WIRE-04 / C05-01).
    void SetPaused(bool paused) noexcept;
    [[nodiscard]] bool IsPaused() const noexcept;
    [[nodiscard]] bool IsManualPaused() const noexcept;
    [[nodiscard]] bool IsHostBlocked() const noexcept;
    // Only for the immediately preceding suspend notification. A deferred release
    // keeps input blocked until the next lifecycle notification retries it.
    [[nodiscard]] bool CanDeferInputRelease(bool entering, const Result<void>& notification) const noexcept;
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
    // Platform text is UTF-8. Deliver a commit once, separately from physical key events.
    [[nodiscard]] bool WantsTextInput() const noexcept;
    // Opaque lifetime of the current editable focus. Zero means unavailable.
    // Native input sessions must discard updates addressed to an older value.
    [[nodiscard]] uint64_t TextInputGeneration() const noexcept;
    [[nodiscard]] bool QueryTextCaret(float& x, float& y, float& height) const noexcept;
    [[nodiscard]] Result<void> FeedTextInput(StringView utf8) noexcept;
    [[nodiscard]] Result<void> ImeSetComposition(StringView preeditUtf8) noexcept;
    [[nodiscard]] Result<void> ImeCommitComposition(StringView commitUtf8) noexcept;
    [[nodiscard]] Result<void> ImeCancelComposition() noexcept;
    [[nodiscard]] Result<void> FeedKey(uint32_t keyCode, bool down, bool repeat = false,
                                       uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                           uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedKeyWithModifiers(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                    uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedKeyWithModifiersHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                        uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedWheel(float deltaX, float deltaY, float logicalX, float logicalY,
                                         uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedWheelHiLo(float deltaX, float deltaY, float logicalX, float logicalY,
                                             uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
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

    // Gamepad raw input ingestion & modality synchronization (CORE-46 GAP-46-01).
    [[nodiscard]] Result<input::DeviceId> ConnectGamepadInput(uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> DisconnectGamepadInput(input::DeviceId device, uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedGamepadButton(input::DeviceId device, uint32_t code, bool down,
                                                 uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedGamepadAxis(input::DeviceId device, uint32_t code, float x, float y,
                                               uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedGamepadStick(input::DeviceId device, uint32_t code, float rawX, float rawY,
                                                uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedGamepadStick(input::DeviceId device, uint32_t code, float rawX, float rawY,
                                                const input::AnalogStickConfig& config,
                                                uint64_t hostUs = 0u) noexcept;

    // Level / scene / reset controls.
    [[nodiscard]] Result<void> LoadLevel(uint32_t levelId, StringView sceneName) noexcept;
    [[nodiscard]] Result<void> Restart() noexcept;

    // Localization control (joint C13/C15/C16 checked transaction; supports arbitrary project locales).
    [[nodiscard]] Result<void> RegisterLocaleCsv(StringView localeTag, StringView csvUtf8) noexcept;
    [[nodiscard]] Result<void> SetLocale(StringView localeTag) noexcept;
    [[nodiscard]] Result<void> SetLocaleWithWindowOverrides(
        StringView localeTag, Span<const UiWindowLocaleReloadItem> windowOverrides) noexcept;
    void SetHudLocaleCandidateRmlOverride(StringView rmlUtf8) noexcept;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    void SetHudLastFieldFaultForTest(bool enable) noexcept;
#endif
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
    // An explicit override transfers this GUID to the project. Unregister it before mounting a catalog
    // that uses the same GUID. Retire users first, including hidden scene sprites and UI image slots.
    [[nodiscard]] Result<void> RegisterProjectTextureRGBA8(uint64_t assetId, uint32_t width, uint32_t height,
                                                           Span<const uint8_t> rgbaPixels,
                                                           bool premultiplied = false) noexcept;
    [[nodiscard]] Result<void> UnregisterProjectTexture(uint64_t assetId) noexcept;
    void InvalidateExternalTextureViews() noexcept;
    [[nodiscard]] ExternalViewCacheStats ExternalViewStats() const noexcept;
    [[nodiscard]] Result<void> LoadCookedSpriteBundle(StringView manifestJson, uint64_t rootGuid,
                                                      Span<const CookedArtifactBlob> blobs) noexcept;
    [[nodiscard]] Result<StagedSpriteUploadTicket> StageExternalSpriteUploadRGBA8(
        uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept;
    void AcquireSpriteReaderLease() noexcept;
    void ReleaseSpriteReaderLease() noexcept;
    void ReclaimRetiredTextures() noexcept;
    // Owner thread. Coalesce host pressure notifications until a safe frame tail.
    void RequestAssetTrim(uint64_t targetBytes) noexcept;
    [[nodiscard]] AssetTrimReport AssetTrimStatus() const noexcept;
    [[nodiscard]] AssetTextureStateInfo AssetTextureState() const noexcept;

    // C08-01 shader warmup manifest & built-in/project pipeline telemetry.
    [[nodiscard]] Result<void> LoadShaderWarmupManifest(StringView manifestJson,
                                                        Span<const StringView> requiredVariantKeys = {},
                                                        Span<const uint8_t> projectBundleBytes = {},
                                                        bool rejectStaleDiskCache = true) noexcept;
    [[nodiscard]] ShaderWarmupStats LastShaderWarmupStats() const noexcept;

    // TD-025 + TD-019: Formal Web/Native cold-start & reload presentation auto-mounting,
    // custom project material shader pipeline registration (with automatic RebindDevice recovery),
    // and Spine/Compute capability + validation hook passthrough.
    [[nodiscard]] Result<void> ConfigurePresentationCapabilities(
        bool explicitEmptyCatalog, bool enableSpine, bool enableCompute,
        const PresentationValidationCallbacks& validation = {}) noexcept;
    [[nodiscard]] Result<void> AutoMountPresentationPackage(const PresentationAutoMountRequest& request) noexcept;
    [[nodiscard]] Result<void> RegisterProjectMaterialsFromPackage(
        Span<const uint8_t> shaderManifestV2Bytes, Span<const uint8_t> singleShaderBundleBytes,
        Span<const PresentationNamedShaderBundle> shaderBundles = {},
        Span<const ProjectMaterialMountSpec> explicitMaterials = {}, bool autoDiscoverAll = true,
        StringView activeSceneId = {}) noexcept;
    [[nodiscard]] Result<PresentationEffectPlan> SelectPresentationEffectPlan(
        PresentationEffectMode mode, bool hasDependencyGroup, bool hasAnalyticPlan) const noexcept;
    [[nodiscard]] PresentationAutoMountReport QueryPresentationAutoMountReport() const noexcept;

    // CORE-08: Runtime-owned Spine animation event -> VFX burst trigger rules driven automatically
    // during normal Runtime2DApp frames via RuntimeSpine::SetStepEventObserver -> SpineEventVfxTriggerTable.
    [[nodiscard]] Result<void> RegisterSpineEventVfxTrigger(
        StringView eventName, uint64_t vfxInstanceId, uint32_t burstCount,
        uint32_t tintOverride = 0u, uint32_t emitterIndex = UINT32_MAX,
        uint32_t expectedPlayGeneration = 0u) noexcept;
    [[nodiscard]] bool RemoveSpineEventVfxTrigger(
        StringView eventName, uint64_t vfxInstanceId, uint32_t emitterIndex = UINT32_MAX) noexcept;
    void ClearSpineEventVfxTriggers() noexcept;
    [[nodiscard]] uint32_t SpineEventVfxTriggerCount() const noexcept;
    [[nodiscard]] uint64_t SpineEventVfxBurstsTriggered() const noexcept;

    // Data-driven VFX emitter & multi-emitter effect JSON loading (C18-01 transactional; bad JSON preserves active).
    [[nodiscard]] Result<void> SetPresentationVfxBackend(const LiveVfxBackend& backend) noexcept;
    [[nodiscard]] Result<void> LoadVfxEmitterJson(StringView emitterJsonUtf8) noexcept;
    [[nodiscard]] Result<void> LoadVfxEffectJson(StringView effectJsonUtf8, uint32_t qualityTier = 0u) noexcept;
    [[nodiscard]] uint64_t ActiveVfxEmitterHash() const noexcept;
    [[nodiscard]] StringView ActiveVfxEmitterName() const noexcept;
    [[nodiscard]] VfxRenderStats LastVfxRenderStats() const noexcept;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    [[nodiscard]] Result<void> SetActiveVfxPositionForTest(float x, float y) noexcept;
#endif

    // Install project-relative RML/RCSS after Initialize and before the first fixed step.
    // The UI owns the bytes. Discard the unpublished session on registration failure.
    [[nodiscard]] Result<void> RegisterProjectUiFile(StringView path, StringView contentUtf8) noexcept;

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
    // Live worker-thread policy reconfiguration on the owner thread between frames/steps.
    // Rejects calls inside job callbacks, NoWaitScope, active steps, busy pools, or with invalid
    // policy/chunk sizes while keeping the existing session and worker pool intact.
    [[nodiscard]] Result<void> ReconfigureWorkerThreads(int32_t policy) noexcept;
    [[nodiscard]] Result<void> ReconfigureWorkerThreads(const WorkerThreadConfig& workerConfig) noexcept;
    [[nodiscard]] RuntimeJobDiagnostics QueryJobDiagnostics() const noexcept;
    // Nonempty synchronous passes reject a worker, a NoWaitScope or a busy pool
    // before borrowing scratch data. Retry from the owner once it can wait.
    [[nodiscard]] Result<uint64_t> RunWorkerJobPass(uint32_t itemCount = 32u) noexcept;
    [[nodiscard]] Result<uint64_t> RunWorkerJobPassWithGrain(uint32_t itemCount, uint32_t grain) noexcept;
    void SetVisibilityJobGrain(uint32_t grain) noexcept;
    [[nodiscard]] uint32_t VisibilityJobGrain() const noexcept;
    void SetTransformJobGrain(uint32_t grain) noexcept;
    [[nodiscard]] uint32_t TransformJobGrain() const noexcept;
    [[nodiscard]] Result<RuntimeWorldTicket> BeginWorldJobTicket() noexcept;
    [[nodiscard]] Result<void> CompleteWorldJobTicket(const RuntimeWorldTicket& ticket) noexcept;
    // Commits staged parallel transform + visibility candidate outputs only if the ticket matches
    // the active session, WorldKey, and world data generation. Stale tickets are discarded with zero writes.
    [[nodiscard]] Result<void> CommitWorldJobResults(const RuntimeWorldTicket& ticket,
                                                     Span<const ActorTransformCandidate> transforms,
                                                     Span<const ActorVisibilityResult> visibility) noexcept;
    [[nodiscard]] uint64_t ActiveWorldKey() const noexcept;
    [[nodiscard]] SimulationMode ActiveSimulationMode() const noexcept;
    [[nodiscard]] ResolvedDriverBinding ActiveDriverBinding() const noexcept;
    [[nodiscard]] Span<const ActorTransformCandidate> LastActorTransformCandidates() const noexcept;
    [[nodiscard]] Span<const ActorTransformCandidate> LastVisualActorTransformCandidates() const noexcept;
    [[nodiscard]] Span<const ActorVisibilityResult> LastActorVisibility() const noexcept;
    [[nodiscard]] Span<const ActorVisibilityResult> LastVisualActorVisibility() const noexcept;
    [[nodiscard]] VisibilityPassStats LastFixedStepVisibilityStats() const noexcept;
    [[nodiscard]] VisibilityPassStats LastVisualVisibilityStats() const noexcept;
    [[nodiscard]] ExtractedFrameSnapshotInfo LastExtractedSnapshot() const noexcept;
    [[nodiscard]] RenderStageCostStats LastRenderStageCostStats() const noexcept;
    [[nodiscard]] RenderGraphTelemetry LastRenderGraphTelemetry() const noexcept;
    [[nodiscard]] uint32_t ActiveDeviceGeneration() const noexcept;

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Borrowed from the current primary effect until its bindings or device change.
    [[nodiscard]] rhi::TextureHandle InspectVfxOutputTexture(uint32_t emitterIndex, uint32_t outputIndex) const noexcept;
    [[nodiscard]] bool InspectProjectTexture(uint64_t guid, uint32_t variant, ProjectTextureSnapshot& out) const noexcept;
    [[nodiscard]] bool InspectPresentationSprite(uint64_t uuidHigh, uint64_t uuidLow, uint64_t componentKey,
                                                 PresentationSpriteSnapshot& out) const noexcept;
    // C22-04 deterministic fault injection hooks for RenderGraph / StageExtract / VFX device rebuild counterexamples.
    void SetRenderGraphFaultModeForTest(RenderGraphFaultMode mode) noexcept;
    void SetExtractFaultForTest(bool failNextExtract) noexcept;
    void SetOffscreenPublishOrdinalFaultForTest(uint32_t ordinal) noexcept;
    void SetVfxRebuildFaultForTest(bool failNextRebuild) noexcept;
#endif

    // C22-05 / P0-02 / P1-02: Active scene entity handle inspection & pending UI action diagnostics.
    [[nodiscard]] uint32_t QueryActiveSceneEntities(Span<ActiveSceneEntityInfo> outEntities) const noexcept;
    [[nodiscard]] bool IsSceneEntityAlive(uint64_t rawHandle) const noexcept;
    [[nodiscard]] uint32_t PendingUiActionCount() const noexcept;

    // C22-05 / G13 -> G15: Owner-thread PAL AsyncReadQueue integration (retires on world switch & Shutdown).
    [[nodiscard]] ScriptLevelReadStatus ScriptLevelRead() const noexcept;
    void SetAsyncReadProducerHooks(RuntimeAsyncReadProducerHooks hooks) noexcept;
    [[nodiscard]] Result<RuntimeAsyncReadTicket> SubmitAsyncRead(
        StringView path, uint64_t declaredBytes, void* callbackCtx,
        void (*callbackFn)(void* ctx, RuntimeAsyncReadTicket ticket, ErrorCode err,
                           Span<const uint8_t> bytes) noexcept) noexcept;
    [[nodiscard]] bool CompleteAsyncRead(RuntimeAsyncReadTicket ticket, ErrorCode err,
                                         Span<const uint8_t> payload) noexcept;
    [[nodiscard]] bool CompleteAsyncReadHiLo(uint32_t sessionHi, uint32_t sessionLo, uint32_t worldHi,
                                             uint32_t worldLo, uint32_t requestHi, uint32_t requestLo,
                                             uint32_t versionHi, uint32_t versionLo, ErrorCode err,
                                             Span<const uint8_t> payload) noexcept;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    [[nodiscard]] bool CompleteAsyncReadProducerForTest(RuntimeAsyncReadTicket ticket, ErrorCode err,
                                                        Span<const uint8_t> payload) noexcept;
#endif
    [[nodiscard]] bool CancelAsyncRead(RuntimeAsyncReadTicket ticket) noexcept;
    void PumpAsyncReads() noexcept;
    [[nodiscard]] RuntimeAsyncReadMetrics AsyncReadMetrics() const noexcept;

    // C22-05: Development-only C24-01 AI Probe observation entry & compiled/active module inventory.
    // Under NOVA_SHIPPING=1 / NOVA_DIAG_SHIPPING=1, AI Probe symbols are completely stripped and
    // Enable/Begin/Complete/Reset return ErrorCode::UnsupportedPlatform.
    [[nodiscard]] ActiveModulesReport QueryActiveModules() const noexcept;
    [[nodiscard]] Result<void> EnableDevObservation(uint64_t bundleDigest = UINT64_C(0xC2205D01)) noexcept;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    // Borrowed until shutdown. Submit delayed samples on the runtime owner thread.
    [[nodiscard]] diag::FrameProfiler* DevFrameProfiler() noexcept;
    // Optional non-owning C23 TelemetryCollector receiving live subsystem snapshots on fixed-step
    // and render frame completion (strictly compiled out under NOVA_SHIPPING / NOVA_DIAG_SHIPPING).
    void AttachTelemetryCollector(diag::TelemetryCollector* collector) noexcept;
    [[nodiscard]] diag::TelemetryCollector* QueryTelemetryCollector() const noexcept;
    [[nodiscard]] Result<String> InspectDevSceneJson() noexcept;
    // True only for an exact match to the current presentation. Zero is a valid initial
    // watermark. This reports committed raw input, not a count of handled UI actions.
    [[nodiscard]] bool QueryPresentedRawInputSequence(uint64_t& out) const noexcept;
#endif
    void DisableDevObservation() noexcept;
    [[nodiscard]] Result<DevObservationTicket> BeginDevGpuObservation(uint32_t maxWidth = 640u) noexcept;
    [[nodiscard]] Result<DevObservationFrameSummary> CompleteDevGpuObservation(DevObservationTicket ticket) noexcept;
    [[nodiscard]] Result<void> ResetDevObservation(uint64_t seed) noexcept;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    void SetDevObservationFaultForTest(DevObservationFaultMode mode) noexcept;
#endif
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
    struct UiGlyphStats {
        uint64_t fullPageRebuilds = 0u;
        uint64_t regularWaitIdleCount = 0u;
        uint64_t dirtyUploads = 0u;
    };
    // Cumulative within this UI session. An unavailable UI is not a zero-count sample.
    [[nodiscard]] bool QueryUiGlyphStats(UiGlyphStats& out) const noexcept;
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
    [[nodiscard]] Result<void> InitializeInternal(const ProjectConfig& config, PackageMount mount, void* context,
                                                  uint32_t visibilityChunkSize, uint32_t transformChunkSize) noexcept;
    [[nodiscard]] bool CanDriveWorld() const noexcept;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    void PublishSubsystemTelemetry() noexcept;
#endif
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Exercise asynchronous stack delivery without exposing UI implementation headers.
    friend Result<uint64_t> BeginWindowForTest(Runtime2DApp&, StringView, StringView) noexcept;
    friend Result<void> CompleteWindowForTest(Runtime2DApp&, uint64_t) noexcept;
    friend bool WindowPreparingForTest(Runtime2DApp&, StringView) noexcept;
#endif

    AllocatorContext m_allocator{};
    Runtime2DAppImpl* m_impl = nullptr;
    // Outer-owner retention if parent DeallocateRaw rejects freeing Runtime2DAppImpl after destruction (C02-01).
    TrackedOwnerBacklog m_finalReleases;
    void* m_retainedImplStorage = nullptr;
    size_t m_retainedImplBytes = 0u;
    size_t m_retainedImplAlign = 0u;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    diag::TelemetryCollector* m_telemetryCollector = nullptr;
    uint64_t m_scriptReloadGeneration = 0u;
    uint64_t m_lastScriptReloadDurationUs = 0u;
    uint32_t m_scriptStructuredErrorCount = 0u;
#endif
};

} // namespace nova::runtime2d
