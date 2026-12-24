#pragma once

#include <stddef.h>
#include <stdint.h>

#include <foundation.hpp>

#include "action_map.hpp"
#include "input_router.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "math/rect2.hpp"
#include "math/vec2.hpp"
#include "screen_adapter.hpp"

namespace nova::ui {
class UiSystem;
class UiWindowStack;
}

namespace nova::i18n {
class LocalizationServer;
struct LocaleSnapshot;
}

namespace nova::runtime2d {

inline constexpr uint32_t kDefaultViewportWidth = 640u;
inline constexpr uint32_t kDefaultViewportHeight = 384u;
inline constexpr uint32_t kDefaultFixedHz = 60u;
inline constexpr double kDefaultFixedDt = 1.0 / 60.0;
inline constexpr double kDefaultMaxFrameDelta = 0.25;
inline constexpr uint32_t kDefaultMaxSubSteps = 4u;

inline constexpr uint32_t kMaxActors = 64u;
inline constexpr uint32_t kDefaultSceneEntityCapacity = 512u;
inline constexpr uint32_t kMaxScriptFields = 16u;

// Canonical input action IDs wired into nova::input::ActionMap.
inline constexpr uint64_t kActionMove = 1u;
inline constexpr uint64_t kActionJump = 2u;
inline constexpr uint64_t kActionPrimary = 3u;
inline constexpr uint64_t kActionSecondary = 4u;
inline constexpr uint64_t kActionPause = 5u;
inline constexpr uint64_t kActionPointer = 6u;

// Canonical UI action IDs dispatched through UiSystem.
inline constexpr uint32_t kUiActionPrimary = 1001u;
inline constexpr uint32_t kUiActionToggleLocale = 1002u;
inline constexpr uint32_t kUiActionRestart = 1003u;

// Normalized platform-independent key codes (shared by Web and Android shells).
enum KeyCode : uint32_t {
    KeyNone = 0u,
    KeyEnter = 13u,
    KeyEscape = 27u,
    KeySpace = 32u,
    KeyLeft = 37u,
    KeyUp = 38u,
    KeyRight = 39u,
    KeyDown = 40u,
    KeyA = 65u,
    KeyD = 68u,
    KeyJ = 74u,
    KeyK = 75u,
    KeyP = 80u,
    KeyS = 83u,
    KeyW = 87u,
    KeyX = 88u,
    KeyZ = 90u,
    MouseLeft = 256u,
    MouseRight = 257u,
};

struct RawKeyEvent {
    uint32_t code = KeyNone;
    bool down = false;
    bool repeat = false;
    uint64_t hostUs = 0u;
};

struct RawPointerEvent {
    float logicalX = 0.0f;
    float logicalY = 0.0f;
    uint64_t pointerId = 1u;
    uint32_t buttonCode = MouseLeft;
    bool isButtonEvent = false;
    bool down = false;
    uint64_t hostUs = 0u;
};

// Serializable generic 2D actor record (zero raw handles or pointers).
struct ActorState2D {
    uint64_t uuidHigh = 0u;
    uint64_t uuidLow = 0u;
    uint64_t parentUuidHigh = 0u;
    uint64_t parentUuidLow = 0u;
    uint32_t kind = 0u;
    uint32_t flags = 0u;
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float width = 24.0f;
    float height = 24.0f;
    float rotation = 0.0f;
    int32_t hp = 100;
    uint32_t colorRgba = 0xFFFFFFFFu;
    uint32_t atlasTile = 0u;
    int64_t custom[4]{};
    bool active = false;
};

struct ScriptFieldKV {
    uint64_t fieldId = 0u;
    int64_t value = 0;
};

inline constexpr uint32_t kWorldSnapshotSchemaVersion = 2u;

// Complete in-memory 2D world state snapshot (for Reset/Level/deterministic hash inspection).
// C22-01 compatibility contract: score, levelProgress, actionCount, and jumpCount are retained
// strictly as version-compatible carriers; their widths, field order, and canonical hash order
// remain frozen. Generic runtime stages must not mutate them outside explicit simulation drivers.
struct WorldSnapshotData {
    uint32_t schemaVersion = kWorldSnapshotSchemaVersion;
    uint32_t levelId = 1u;
    char gameId[48]{};
    char sceneName[48]{};
    char activeLocale[32]{};
    uint64_t simTick = 0u;
    uint64_t rngState = 0u;
    uint64_t rngInc = 0u;
    int32_t score = 0;
    int32_t levelProgress = 0;
    uint32_t actionCount = 0u;
    uint32_t jumpCount = 0u;
    float cameraX = 320.0f;
    float cameraY = 192.0f;
    float cameraZoom = 1.0f;
    float cameraRotation = 0.0f;
    uint64_t vfxStepCount = 0u;
    uint32_t scriptVersion = 1u;
    uint32_t scriptFieldCount = 0u;
    ScriptFieldKV scriptFields[kMaxScriptFields]{};
    uint32_t actorCount = 0u;
    ActorState2D actors[kMaxActors]{};
};

struct ScriptTickInput {
    uint64_t simTick = 0u;
    float moveX = 0.0f;
    float moveY = 0.0f;
    bool jumpPressed = false;
    bool primaryPressed = false;
    bool secondaryPressed = false;
    bool uiActionClicked = false;
    uint32_t levelId = 1u;
};

struct ScriptTickOutput {
    int32_t scoreDelta = 0;
    int32_t progressDelta = 0;
    float speedMultiplier = 1.0f;
    uint32_t scriptVersion = 1u;
    bool requestLevelAdvance = false;
    bool statusUpdated = false;
    char statusUtf8[64]{};
};

class IScriptWorldContext;

// Pure Foundation script host contract (zero daScript or STL leakage per ADR-0012).
// Legacy Step(ScriptTickInput, ScriptTickOutput) stays compilable during G13 -> G14 transition;
// hosts implementing the unified G13/G14 world bridge override SupportsWorldContext(), ResetWorld(),
// and StepWorld() using engine/runtime_2d/script_world_api.hpp.
class IScriptHost2D {
public:
    virtual ~IScriptHost2D() = default;
    [[nodiscard]] virtual Result<void> LoadSource(StringView moduleName, StringView dasSource) noexcept = 0;
    [[nodiscard]] virtual Result<void> TryReload(StringView moduleName, StringView dasSource) noexcept = 0;
    [[nodiscard]] virtual Result<void> Step(const ScriptTickInput& input, ScriptTickOutput& out) noexcept = 0;
    [[nodiscard]] virtual Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept = 0;
    [[nodiscard]] virtual Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept = 0;
    [[nodiscard]] virtual Result<void> Reset() noexcept = 0;
    [[nodiscard]] virtual uint32_t CurrentVersion() const noexcept = 0;
    [[nodiscard]] virtual uint32_t BindingFailureCount() const noexcept = 0;
    [[nodiscard]] virtual StringView LastDiagnostic() const noexcept { return StringView(); }

    // Unified IScriptWorldContext bridge (G13 -> G14, RFC-0012 WP-11/WP-12).
    [[nodiscard]] virtual uint64_t BoundTypeGuid() const noexcept { return 0u; }
    [[nodiscard]] virtual bool SupportsWorldContext() const noexcept { return false; }
    [[nodiscard]] virtual Result<void> ResetWorld(IScriptWorldContext& /*world*/) noexcept {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Runtime2D.Script"),
                                           StringView("IScriptWorldContext not implemented by script host"), 1u});
    }
    [[nodiscard]] virtual Result<void> StepWorld(IScriptWorldContext& /*world*/) noexcept {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Runtime2D.Script"),
                                           StringView("IScriptWorldContext not implemented by script host"), 2u});
    }
};

// Optional platform-specific GPU readback hook (keeps Vulkan/WebGL2 headers out of runtime_2d).
class IReadbackProvider {
public:
    virtual ~IReadbackProvider() = default;
    [[nodiscard]] virtual Result<void> ReadTextureRGBA8(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                                        Span<uint8_t> outRgba) noexcept = 0;
};

// Normalized input summary passed to pluggable game simulations on each fixed tick.
struct SimulationInput {
    uint64_t simTick = 0u;
    float fixedDt = static_cast<float>(kDefaultFixedDt);
    Vec2 move{};
    bool jumpHeld = false;
    bool jumpJustPressed = false;
    bool jumpBuffered = false;
    bool primaryHeld = false;
    bool primaryJustPressed = false;
    bool secondaryHeld = false;
    bool secondaryJustPressed = false;
    Vec2 pointerLogical{};
    bool pointerDown = false;
    bool uiActionTriggered = false;
};

// Pluggable game simulation contract for arbitrary independent 2D games (P0-2).
class IGameSimulation {
public:
    virtual ~IGameSimulation() = default;
    [[nodiscard]] virtual Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId,
                                               StringView sceneName) noexcept = 0;
    [[nodiscard]] virtual Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& input,
                                                   const ScriptTickOutput* scriptOut) noexcept = 0;
};

// Runtime delivery mode (docs/architecture/GAME_BOUNDARY.md).
// Only Runtime2D is valid for active runtime delivery; retired Static/Full2D modes are rejected.
enum class RuntimeMode : uint8_t {
    Runtime2D = 0u,
    RetiredStatic = 1u,
    RetiredFull2D = 2u,
    Unknown = 3u,
};

// Simulation rule mode (docs/architecture/GAME_BOUNDARY.md & C22-01):
// - DefaultSandbox (0): legacy built-in sandbox rules (retained for pre-C22-03 callers under LegacyCompatible;
//   explicitly rejected when DriverSelectionPolicy::ExplicitRequired is active).
// - ScriptDriven (1): pure data/script-driven runtime with ZERO built-in +10/+5/patrol/pickup/
//   auto-follow/first-actor assumptions.
// - CustomSimulation (2): caller-injected IGameSimulation instance (owned by caller until Shutdown() completes).
// - Unspecified (3): explicitly undeclared simulation mode (always rejected; never silently falls back).
enum class SimulationMode : uint8_t {
    DefaultSandbox = 0u,
    ScriptDriven = 1u,
    CustomSimulation = 2u,
    Unspecified = 3u,
};

// Driver resolution policy for Runtime2DApp::Initialize (C22-01 migration boundary):
// - LegacyCompatible (0): preserves pre-C22-03 caller defaults while rejecting explicit driver conflicts,
//   SimulationMode::Unspecified, and retired RuntimeMode values.
// - ExplicitRequired (1): target C22-03 / C25-01 production contract; rejects undeclared modes and
//   DefaultSandbox fallback, requires an active scriptHost for ScriptDriven, and requires a non-null
//   IGameSimulation for CustomSimulation.
enum class DriverSelectionPolicy : uint8_t {
    LegacyCompatible = 0u,
    ExplicitRequired = 1u,
};

// Effective simulation driver chosen by the single convergence point ResolveDriverSelection().
enum class ResolvedDriverKind : uint8_t {
    None = 0u,
    LegacyDefaultSandbox = 1u,
    ScriptDriven = 2u,
    CustomSimulation = 3u,
};

// Explicit ownership classification for simulation and script contexts (C22-01).
enum class SimulationOwnership : uint8_t {
    None = 0u,
    RuntimeInternalLegacySandbox = 1u, // Legacy sandbox adapter owned by Runtime2DAppImpl
    RuntimeInternalScriptAdapter = 2u, // Adapter owned by Runtime2DAppImpl; IScriptHost2D owned by host/caller
    CallerOwnedSimulation = 3u,        // IGameSimulation instance owned by caller until Shutdown() completes
};

// Deterministic status produced by InspectDriverSelection() / ResolveDriverSelection().
enum class DriverSelectionStatus : uint8_t {
    Ok = 0u,
    UnsupportedRuntimeMode = 1u,
    UndeclaredSimulationMode = 2u,
    LegacySandboxForbidden = 3u,
    ConflictingDriverDeclaration = 4u,
    MissingScriptHost = 5u,
    MissingCustomSimulation = 6u,
};

// Immutable description of the driver binding resolved from ProjectConfig.
struct ResolvedDriverBinding {
    DriverSelectionStatus status = DriverSelectionStatus::Ok;
    RuntimeMode runtimeMode = RuntimeMode::Runtime2D;
    SimulationMode declaredMode = SimulationMode::DefaultSandbox;
    SimulationMode effectiveMode = SimulationMode::DefaultSandbox;
    DriverSelectionPolicy policy = DriverSelectionPolicy::LegacyCompatible;
    ResolvedDriverKind driverKind = ResolvedDriverKind::None;
    SimulationOwnership simulationOwnership = SimulationOwnership::None;
    // Borrowed IScriptHost2D* supplied by host/caller. Having a scriptHost does NOT imply ScriptDriven.
    bool hasScriptHost = false;
    // Borrowed IGameSimulation* supplied by caller (must outlive Runtime2DApp::Shutdown()).
    bool hasCustomSimulation = false;
    // True only when legacy sandbox policies (auto camera follow, +10/+5 click reward, actor[0] anchor) are active.
    bool usesLegacySandboxPolicy = false;
    // True when caller explicitly declared a driver mode rather than relying on implicit defaults.
    bool explicitModeDeclared = false;
};

// Pure Foundation UI window layer mode (hides RmlUi/UiWindowStack types per ADR-0012).
enum class UiLayerMode : uint8_t {
    Overlay = 0u,
    Modal = 1u,
    Exclusive = 2u,
};

struct UiWindowRequest {
    StringView windowId{};
    UiLayerMode mode = UiLayerMode::Overlay;
    StringView rmlContent{};
    StringView styleContent{};
    StringView defaultFocusElementId{};
    StringView backdropElementId{};
    bool handleBackAction = true;
    bool closeOnBackdropClick = false;
    Span<const StringView> requiredHitElementIds{};
};

// Host lifecycle suspend reason bits aligned with nova::pal::SuspendReason (C05-01).
enum class HostSuspendReason : uint32_t {
    None = 0u,
    Blur = 1u << 0u,
    Hidden = 1u << 1u,
    PageSuspend = 1u << 2u,
    HostSuspend = 1u << 3u,
    DeviceLost = 1u << 4u,
    SurfaceLost = 1u << 5u,
};

// Explicit input mapping policy mirrored from InputMappingPolicy for ProjectConfig (C14-01 / C22-03).
enum class RuntimeInputMappingPolicy : uint8_t {
    LegacyDefaultFallback = 0u,
    ExplicitRequired = 1u,
    ExplicitNoBindings = 2u,
};

// Per-window locale reload specification for joint C13/C15/C16 locale switching.
struct UiWindowLocaleReloadItem {
    StringView windowId{};
    StringView rmlContent{};
    StringView styleContent{};
    bool reloadDocument = true;
    bool applyStyle = false;
    Span<const StringView> requiredHitElementIds{};
};

// Telemetry comparing direct UI submission against retired intermediate scratch-canvas copy (C15 §6.4).
struct UiRenderCostStats {
    uint64_t uiScratchCopyBytes = 0u;
    uint64_t uiScratchCopyDraws = 0u;
    uint64_t graphics2DDirectCpuBytes = 0u;
    uint64_t uiCpuTransformBytes = 0u;
    uint64_t uiTextureUploadBytes = 0u;
    uint64_t uiGeometryUploadBytes = 0u;
    uint64_t uiGeometryCacheHits = 0u;
    uint64_t uiGeometryRequests = 0u;
    uint64_t uiBatchNotifications = 0u;
    uint64_t uiPageSamples = 0u;
    uint32_t uiSubmittedChunksLastFrame = 0u;
};

// Per-actor world bounds & frustum visibility computed by JobSystem::ParallelFor and consumed by Renderer2D.
struct ActorVisibilityResult {
    Rect2 worldBounds{};
    uint32_t actorIndex = 0u;
    uint32_t boundsHash = 0u;
    bool active = false;
    bool visible = false;
};

struct RenderFrameStats {
    uint32_t batchCount = 0u;
    uint32_t drawCalls = 0u;
    uint32_t instancedDraws = 0u;
    uint32_t meshDraws = 0u;
    uint32_t chunksSubmitted = 0u;
    uint64_t uploadBytes = 0u;
    uint32_t culledSprites = 0u;
    uint32_t waitIdleCalls = 0u;
    uint32_t readbackCount = 0u;
    uint64_t orderHash = 0u;
    rhi::SubmissionToken submissionToken{};
    uint32_t jobVisibleSprites = 0u;
    uint32_t jobCulledSprites = 0u;
    uint64_t visibilityHash = 0u;
};

struct RuntimeMemoryReport {
    // Real live and simultaneous peak bytes across MemoryAccounting managed domains
    // (backed directly by injected AllocatorContext allocations; excludes unmanaged
    // third-party internal allocators such as daScript/RmlUi internal new/malloc or GPU driver VMA).
    uint64_t globalActiveBytes = 0u;
    uint64_t globalPeakActiveBytes = 0u;
    uint64_t globalFailureCount = 0u;
    uint64_t runtimeActiveBytes = 0u;
    uint64_t runtimePeakBytes = 0u;
    uint64_t renderActiveBytes = 0u;
    uint64_t renderPeakBytes = 0u;
    uint64_t uiActiveBytes = 0u;
    uint64_t uiPeakBytes = 0u;
    uint64_t jobsActiveBytes = 0u;
    uint64_t jobsPeakBytes = 0u;
    // Exact byte footprint of Renderer2D-created RHI textures and GPU buffers (tracked separately from CPU heap).
    uint64_t gpuResourceBytes = 0u;
    bool includesUnmanagedThirdParty = false;
    // Untrusted counters show the last trusted sample. Do not use for admission.
    bool globalTrusted = false;
    uint32_t invalidDomains = 0u;
};

struct RuntimeSnapshot {
    uint64_t simTick = 0u;
    uint64_t kernelTick = 0u;
    double droppedBacklogSeconds = 0.0;
    bool paused = false;
    bool focused = true;

    char gameId[48]{};
    uint32_t levelId = 1u;
    char sceneName[48]{};
    char activeLocale[32]{};

    int32_t score = 0;
    int32_t levelProgress = 0;
    uint32_t activeActorCount = 0u;
    float primaryActorX = 0.0f;
    float primaryActorY = 0.0f;
    float cameraX = 0.0f;
    float cameraY = 0.0f;
    float cameraZoom = 1.0f;

    // Sum over every emitter of the active project effect, independent of culling.
    uint32_t vfxAliveParticles = 0u;
    uint32_t vfxTrailPoints = 0u;
    uint64_t vfxStepCount = 0u;

    uint32_t uiDrawCommands = 0u;
    uint64_t uiGlyphsRasterized = 0u;
    uint32_t uiRasterizerBackend = 0u;
    uint32_t scriptVersion = 1u;
    uint64_t diagLogEmitted = 0u;
    uint64_t worldStateHash = 0u;

    // Transactional step / render error status (P0-02).
    bool hasFatalError = false;
    char fatalError[256]{};

    // Real JobSystem worker thread status.
    uint32_t workerThreadCount = 0u;
    uint64_t jobsDispatched = 0u;
    uint64_t jobsCompleted = 0u;

    // External sprite texture status.
    bool externalSpriteLoaded = false;
    uint32_t spriteTextureWidth = 0u;
    uint32_t spriteTextureHeight = 0u;

    char hudTitleUtf8[96]{};
    char hudScoreUtf8[96]{};
    char hudStatusUtf8[96]{};
    char hudLevelUtf8[64]{};

    RenderFrameStats lastRenderStats{};
    RuntimeMemoryReport memory{};

    // Decoupled runtime & data-driven subsystem status.
    SimulationMode simulationMode = SimulationMode::DefaultSandbox;
    uint32_t uiWindowStackDepth = 0u;
    bool uiModalActive = false;
    bool deviceLost = false;
    uint64_t vfxEmitterHash = 0u;
};

// RFC-0012 WP-11. Rebuild consumers with the extended ProjectConfig and migrate
// project-specific HUD checks into this optional, synchronous prepare hook.
// A null hook keeps the generic locale path. The caller owns the context through
// Shutdown. Never publish or retain borrowed candidate data here. Returning an
// error cancels the candidate and preserves the currently published locale.
using PrepareHudLocaleFn = Result<void> (*)(void* context, ui::UiSystem& uiSystem,
                                            i18n::LocalizationServer& localization,
                                            const i18n::LocaleSnapshot& candidate, StringView rmlOverride,
                                            bool faultLast, uint32_t& writes) noexcept;

struct ProjectLocaleFallback {
    StringView from{};
    StringView to{};
};

struct InitialLocaleCsv {
    StringView tag{};
    StringView csv{};
};

// Texel bounds within one project PNG. Indices are unique and strictly ascending.
// Native generated data and the Web host both supply the same five uint32_t fields.
struct ProjectAtlasTile {
    uint32_t index = 0u;
    uint32_t x = 0u;
    uint32_t y = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
};
static_assert(sizeof(ProjectAtlasTile) == 5u * sizeof(uint32_t));

struct InitialProjectTexturePng {
    uint64_t assetId = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    bool premultiplied = false;
    Span<const uint8_t> png{};
    // Optional original atlas path. Borrowed through Initialize, like the PNG.
    StringView assetPath{};
    // Optional, borrowed until Initialize returns. Empty selects the full image.
    Span<const ProjectAtlasTile> tiles{};
};

struct InitialProjectUiFile {
    StringView path{};
    StringView contentUtf8{};
};

// One build-verified level identity and its exact exported JSON bytes.
// The builder checks the document's ID and scene and emits the digest of that same file.
struct RuntimeLevelAsset {
    uint32_t levelId = 0u;
    StringView sceneName{};
    StringView path{}; // canonical res:// path, including the .json extension
    uint32_t bytes = 0u;
    uint8_t sha256[32]{};
};

// Per-action analog stick calibration override (CORE-01: precedence per-action > global > engine default).
struct RuntimeActionAnalogCalibration {
    input::ActionId actionId = 0u;
    input::AnalogStickConfig config{};
};

// Named input binding profile definition supplied by project config / builder output (CORE-01).
struct RuntimeInputProfileDef {
    StringView name{};
    Span<const input::InputBinding> bindings{};
};

struct ProjectConfig {
    AllocatorContext allocator{};
    rhi::IDevice* device = nullptr;
    IReadbackProvider* readbackProvider = nullptr;
    // Borrowed; host/caller owns the IScriptHost2D instance & script context until Shutdown() completes.
    IScriptHost2D* scriptHost = nullptr;
    // Borrowed; caller owns the IGameSimulation instance until Shutdown() completes.
    IGameSimulation* simulation = nullptr;
    // Opaque pointer to nova::ui::IGlyphRasterizer (null selects platform default).
    void* glyphRasterizer = nullptr;

    StringView gameId = StringView("nova_sandbox_2d");
    StringView initialSceneName = StringView("stage_01");
    StringView initialLocale = StringView("zh-Hans");
    uint32_t initialLevelId = 1u;
    uint64_t initialRngSeed = UINT64_C(0x9E3779B97F4A7C15);

    uint32_t width = kDefaultViewportWidth;
    uint32_t height = kDefaultViewportHeight;
    float dpr = 1.0f;
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    bool createOffscreenTarget = true;
    bool enableUi = true;
    bool headless = false;

    double fixedDeltaSeconds = kDefaultFixedDt;
    double maxFrameDelta = kDefaultMaxFrameDelta;
    uint32_t maxSubSteps = kDefaultMaxSubSteps;

    // Configurable nova::jobs::JobSystem worker thread count.
    // Android Native defaults to 2 (clamped by available hardware cores); Emscripten safely falls back to 0.
#if defined(__EMSCRIPTEN__)
    uint32_t workerThreadCount = 0u;
#else
    uint32_t workerThreadCount = 2u;
#endif

    // Optional external PNG sprite texture (file path or in-memory PNG bytes; empty uses procedural placeholder).
    StringView externalSpritePngPath{};
    Span<const uint8_t> externalSpritePngBytes{};

    // Optional per-game overrides (empty uses built-in generic templates/tables).
    StringView rmlOverrideUtf8{};
    StringView rcssOverrideUtf8{};
    StringView zhHansCsvOverride{};
    StringView enUsCsvOverride{};
    StringView zhHantCsvOverride{};
    StringView dasScriptName{};
    StringView dasScriptSource{};

    // Simulation mode selection (converged by ResolveDriverSelection()).
    // C22-03: Default switched to explicit entry contract (ExplicitRequired + Unspecified).
    // Undeclared, conflicting, or DefaultSandbox configs are rejected with stage & reason unless
    // caller explicitly opts into LegacyCompatible for comparison fixtures.
    SimulationMode simulationMode = SimulationMode::Unspecified;

    // C22-01 / C22-03 frozen assembly boundary inputs:
    RuntimeMode runtimeMode = RuntimeMode::Runtime2D;
    DriverSelectionPolicy driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    bool simulationModeExplicit = false;

    // C22-02 optional step-boundary & visibility observation/validation hooks (default null = zero overhead).
    // postUpdatePluginHook is registered in a successor EngineApp plugin strictly AFTER Runtime2DPlugin
    // in Stage::PostUpdate; returning an Error aborts the step and triggers Runtime2D's onRollback.
    void* postUpdatePluginContext = nullptr;
    Result<void> (*postUpdatePluginHook)(void* ctx, uint64_t attemptTick) noexcept = nullptr;

    // Optional visibility job validator invoked inside the JobSystem Batch::Transform worker callback;
    // returning an Error fails Batch::Finish with zero partial publish and rolls back the fixed step.
    void* visibilityJobHookContext = nullptr;
    Result<void> (*visibilityJobHook)(void* ctx, uint64_t attemptTick, uint32_t actorIndex) noexcept = nullptr;

    // Optional monotonic nanosecond clock callback sampled outside the memory ledger lock (null uses host clock).
    void* monotonicClockContext = nullptr;
    uint64_t (*monotonicClockNs)(void* ctx) noexcept = nullptr;

    // C22-03 / C23-01 diagnostic session identity (appended at tail; never truncated, never falls back to gameId).
    // Validated via diag::ValidateSessionIdentity whenever requireExplicitSessionIdentity is true OR either
    // buildId or sessionId is supplied.
    StringView buildId{};
    uint64_t sessionId = 0u;
    bool requireExplicitSessionIdentity = false;

    // C22-03 / C14-01 explicit input mapping policy & custom action/binding spans (appended at tail).
    RuntimeInputMappingPolicy inputMappingPolicy = RuntimeInputMappingPolicy::LegacyDefaultFallback;
    Span<const input::ActionDef> customActions{};
    Span<const input::InputBinding> customBindings{};

    // C22-03 / C11-01 screen adaptation, DPR cap, and safe-area policy (appended at tail).
    camera::ScaleMode scaleMode = camera::ScaleMode::Expand;
    camera::SafeAreaPolicy safeAreaPolicy = camera::SafeAreaPolicy::WorldFullBleed_UIInset;
    camera::SafeAreaInsets safeAreaInsets{};
    float maxDpr = 2.0f;

    // G13 / RFC-0012 Pillar 6 extensions (appended at tail; zero breakage for existing callers).
    uint32_t sceneEntityCapacity = kDefaultSceneEntityCapacity;
    bool enableModalBackdropBlur = false;
    bool enableLegacyHudFixture = false;
    PrepareHudLocaleFn prepareHudLocale = nullptr;
    void* hudUserData = nullptr;
    // Project-owned model and action registration before the first window opens.
    // Errors unwind the entire unpublished UI stack during initialization.
    Result<void> (*configureHud)(ui::UiWindowStack&) noexcept = nullptr;

    // Borrowed until Initialize returns. Renderer2D retains its own validated package
    // for device recovery. Both empty selects the embedded module fixture.
    Span<const uint8_t> shaderManifestV2{};
    Span<const uint8_t> builtinNvsh{};
    // Borrowed until Initialize returns. Rebuild callers with this extended
    // config. Each locale must be unique across these tables and the overrides.
    Span<const InitialLocaleCsv> initialLocaleTables{};
    // Explicit graph replaces the default zh-Hant -> zh-Hans -> en-US chain.
    // All nodes must be registered tables. Edges are borrowed during initialization.
    Span<const ProjectLocaleFallback> localeFallbacks{};
    // Opt in to the legacy sample effect anchored to the camera center.
    // Declared project effects and presentation assets take precedence.
    bool enableCompatibilityEmitter = false;
    // Up to 64 unique project images, available to the very first script ResetWorld.
    // This list and its PNG bytes are borrowed only until Initialize returns.
    // A per-image error reports its one-based index in Error::position.
    Span<const InitialProjectTexturePng> initialProjectTextures{};
    // Unique project-relative .rml and .rcss files. Borrowed until Initialize
    // returns. A per-file registration failure reports the one-based file index.
    Span<const InitialProjectUiFile> initialProjectUiFiles{};
    // Nonzero selects the keyboard action group reserved for unconsumed modal input.
    // Zero retains the legacy all-actions modal barrier. Rebuild callers after this extension.
    uint32_t modalInputGroup = 0u;
    // Borrowed until Initialize returns. Up to 256 unique IDs and paths. Empty
    // retains synchronous switching. The host must attach an AsyncVFS producer
    // for mapped script switches. Rebuild consumers after this ABI extension.
    Span<const RuntimeLevelAsset> scriptLevelAssets{};
    // CORE-01 extended input configuration (appended at tail; borrowed until Initialize returns).
    // Precedence for Axis2D gamepad analog calibration: per-action > global > engine default.
    bool hasAnalogCalibration = false;
    input::AnalogStickConfig analogCalibration{};
    Span<const RuntimeActionAnalogCalibration> actionAnalogCalibrations{};
    Span<const RuntimeInputProfileDef> inputProfiles{};
    Span<const input::ComboPattern> comboPatterns{};
    StringView initialInputProfile{};
};

// Pure Foundation summary of EngineApp::LastFrameReport() + Runtime2D joint-commit & quarantine state (C22-02 / C04-01).
struct FixedStepFrameReport {
    uint64_t startTick = 0u;
    uint64_t endTick = 0u;
    uint32_t requestedSteps = 0u;
    uint32_t committedSteps = 0u;
    uint64_t beginAccumulatorTicks = 0u;
    uint64_t inputTicks = 0u;
    uint64_t endAccumulatorTicks = 0u;
    uint64_t clampDroppedTicks = 0u;
    uint64_t substepDroppedTicks = 0u;
    uint64_t fixedStepTicks = 0u;
    double pendingBacklogSeconds = 0.0;
    double droppedBacklogSeconds = 0.0;
    bool realtime = false;
    bool suppressed = false;
    bool hasError = false;
    // Matches nova::Stage numeric values (0=First, 1=FixedUpdate, 2=Update, 3=PostUpdate, 4=Extract, 5=Render, 6=Last).
    uint8_t failedStage = 0u;
    uint64_t failedAttemptTick = 0u;
    Error firstError{};
    bool hasRecoveryError = false;
    Error recoveryError{};
    bool worldQuarantined = false;
    uint64_t worldKey = 0u;
    uint32_t lastStepActorCount = 0u;
    uint32_t lastStepStructureChanges = 0u;
    uint64_t lastStepCandidateBytes = 0u;
    uint64_t lastStepJobWaitNs = 0u;
};

// Cross-boundary world job ticket backed by WorldManager (C06-01 / C03-01).
struct RuntimeWorldTicket {
    uint64_t session = 0u;
    uint64_t worldKey = 0u;
    uint64_t request = 0u;
    uint64_t version = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return session != 0u && worldKey != 0u && request != 0u; }
};

// Step-boundary two-phase reload & drain protocol (C20-01 DasScriptHost2D + C21-01 NovaExtensionSlot).
// Order enforced by Runtime2DApp::ExecuteStepBoundaryReload:
//   Prepare (isolated candidate) -> Stop (halt old dispatch) -> Drain (non-blocking; job system + leases)
//   -> Baseline verification -> Optional Validate -> Zero-alloc Publish -> Post-commit Cleanup (never replays Publish).
// After publish succeeds, cleanup runs once even if script export fails. Such a failure
// quarantines the world until explicit recovery and takes precedence over cleanup errors.
struct StepBoundaryReloadOps {
    void* context = nullptr;
    Result<void> (*prepare)(void* ctx, uint64_t baseline) noexcept = nullptr;
    Result<void> (*stop)(void* ctx) noexcept = nullptr;
    Result<void> (*drain)(void* ctx) noexcept = nullptr;
    Result<void> (*validate)(void* ctx) noexcept = nullptr;
    Result<void> (*publish)(void* ctx, uint64_t baseline) noexcept = nullptr;
    void (*abort)(void* ctx) noexcept = nullptr;
    Result<void> (*cleanup)(void* ctx) noexcept = nullptr;
    bool syncScriptFieldsAfterPublish = true;
};

// ============================================================================
// C22-04 Read-Only Extract Snapshot, RenderGraph, Asset Lease, Shader Warmup & VFX Types
// (Pure Foundation compatible extensions; WorldSnapshotData v2 / RuntimeMemoryReport /
//  RuntimeSnapshot / RenderFrameStats layouts remain frozen.)
// ============================================================================

enum class VisibilityPassTag : uint8_t {
    FixedStepGameplay = 0u,
    VisualInterpolated = 1u,
};

struct VisibilityPassStats {
    VisibilityPassTag tag = VisibilityPassTag::FixedStepGameplay;
    uint64_t worldKey = 0u;
    uint64_t simTick = 0u;
    uint64_t passSeq = 0u;
    uint32_t actorCount = 0u;
    uint32_t visibleCount = 0u;
    uint32_t culledCount = 0u;
    uint64_t visibilityHash = 0u;
};

struct RenderStageCostStats {
    uint64_t extractDurationNs = 0u;
    uint64_t encodeDurationNs = 0u;
    uint64_t presentDurationNs = 0u;
    uint64_t renderGraphCompileNs = 0u;
    bool timingAvailable = true;
};

struct ExtractedFrameSnapshotInfo {
    bool valid = false;
    uint64_t extractSeq = 0u;
    uint64_t worldKey = 0u;
    uint64_t simTick = 0u;
    uint64_t surfaceVersion = 0u;
    uint32_t viewportWidth = 0u;
    uint32_t viewportHeight = 0u;
    Rect2 safeAreaRect{};
    uint64_t assetPublishedVersion = 0u;
    uint64_t assetLeaseSequence = 0u;
    uint32_t deviceGeneration = 0u;
    uint32_t extractedSpriteCount = 0u;
    uint32_t extractedUiDrawCount = 0u;
    bool extractedVfxActive = false;
    uint32_t vfxOutputsEvaluated = 0u;
    uint32_t vfxOutputsCulled = 0u;
    uint32_t vfxOutputsConservativeDrawn = 0u;
    uint32_t vfxOutputsSkippedDeviceLost = 0u;
    uint64_t vfxParticlesTraversed = 0u;
    uint64_t vfxTrailPointsTraversed = 0u;
    uint64_t vfxUploadBytes = 0u;
    double vfxEstimatedCoveragePx2 = 0.0;
    VisibilityPassStats fixedVisibility{};
    VisibilityPassStats visualVisibility{};
    RenderStageCostStats stageCosts{};
};

enum class RenderGraphFaultMode : uint8_t {
    None = 0u,
    OmitSampledTextureDecl = 1u,
    InjectFeedbackLoopDecl = 2u,
    ForceTwoSegmentSplit = 3u,
    FailSecondSegmentPreSubmit = 4u,
    FailMidUpload = 5u,
};

struct RenderGraphTelemetry {
    uint32_t enabledPassCount = 0u;
    uint32_t declaredUseCount = 0u;
    uint32_t dependencyEdgeCount = 0u;
    uint32_t barrierCount = 0u;
    uint64_t planCacheHits = 0u;
    uint64_t planCacheMisses = 0u;
    uint64_t planRecompiles = 0u;
    uint32_t lastInvalidationMask = 0u;
    uint32_t lastTotalSegments = 0u;
    uint32_t lastSucceededSegments = 0u;
    uint32_t lastFailedSegmentIndex = UINT32_MAX;
    bool lastAllSegmentsSucceeded = false;
    bool lastPresented = false;
    bool lastPartialExecutionSuspected = false;
    rhi::SubmissionToken lastValidPrefixToken{};
    uint32_t lastFailureCode = 0u;
    uint32_t lastFailedPassOrdinal = 0u;
    uint32_t bindGroupCacheLimit = 0u;
    uint32_t bindGroupCacheLive = 0u;
    uint64_t bindGroupCacheHits = 0u;
    uint64_t bindGroupCacheCreates = 0u;
    uint64_t bindGroupCacheEvictions = 0u;
    uint64_t busyFrameRejections = 0u;
    uint32_t activeFrameSlot = 0u;
    uint32_t deviceGeneration = 0u;
    uint64_t renderGraphCompileNs = 0u;
    uint64_t encodeDurationNs = 0u;
    uint64_t presentDurationNs = 0u;
};

enum class SpriteAssetSourceKind : uint8_t {
    Procedural = 0u,
    DirectPng = 1u,
    DirectRgba8 = 2u,
    CookedBundle = 3u,
};

struct CookedArtifactBlob {
    uint64_t guid = 0u;
    Span<const uint8_t> bytes{};
};

struct StagedSpriteUploadTicket {
    uint64_t version = 0u;
    uint64_t cpuSequence = 0u;
    rhi::SubmissionToken gpuToken{};

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return version != 0u && cpuSequence != 0u && gpuToken.IsValid();
    }
};

// Last completed CPU trim pass, plus the outstanding request. Payload bytes
// and allocator deltas overlap and must never be added to one another.
struct AssetTrimReport {
    uint64_t pendingBytes = 0;
    uint64_t passes = 0;
    uint64_t requestedBytes = 0;
    uint64_t evictedPayloadBytes = 0;
    uint64_t droppedUploadScratchBytes = 0;
    uint64_t releasedRenderBytes = 0;
    uint64_t shortfallBytes = 0;
    uint64_t retiredLeaseBytes = 0;
    uint32_t scannedSlots = 0;
    bool renderMeasurementValid = false;
};

struct AssetTextureStateInfo {
    SpriteAssetSourceKind sourceKind = SpriteAssetSourceKind::Procedural;
    uint64_t publishedVersion = 0u;
    uint64_t leaseSequence = 0u;
    uint32_t activeReaderCount = 0u;
    uint32_t pendingRetiredTextures = 0u;
    uint64_t reclaimedRetiredTextures = 0u;
    uint64_t rejectedStaleUploads = 0u;
    uint64_t rejectedCookedBundles = 0u;
    uint64_t hydratedGpuBytes = 0u;
    uint64_t peakHydratedGpuBytes = 0u;
    uint32_t cookedClosureVerifiedCount = 0u;
};

struct ShaderWarmupStats {
    uint32_t builtinPipelinesRequired = 4u;
    uint32_t builtinPipelinesCreated = 0u;
    bool projectManifestLoaded = false;
    bool diskCacheCompatible = true;
    bool diskCacheResetRequired = false;
    uint32_t projectEntriesTotal = 0u;
    uint32_t projectEntriesWarmed = 0u;
    uint64_t staleCacheRejections = 0u;
    uint64_t missingRequiredRejections = 0u;
    uint32_t pipelineIndexEntries = 0u;
    uint64_t pipelineIndexHits = 0u;
    uint64_t pipelineIndexMisses = 0u;
    uint64_t builtinFrameHits[4]{};
    uint32_t deviceEpoch = 0u;
};

enum class VfxOutputState : uint8_t {
    Ready = 0u,
    DeviceLost = 1u,
    RebuildStaged = 2u,
};

struct VfxRenderStats {
    VfxOutputState outputState = VfxOutputState::Ready;
    uint64_t activeDeviceGeneration = 0u;
    bool isMultiEmitterEffect = false;
    uint32_t emitterCount = 0u;
    uint32_t bindingCount = 0u;
    uint32_t outputsEvaluated = 0u;
    uint32_t outputsCulled = 0u;
    uint32_t outputsConservativeDrawn = 0u;
    uint32_t outputsSkippedDeviceLost = 0u;
    uint64_t particlesTraversed = 0u;
    uint64_t trailPointsTraversed = 0u;
    uint64_t totalUploadBytes = 0u;
    double totalEstimatedCoveragePx2 = 0.0;
};

// ============================================================================
// C22-05 Lifecycle, Scene Entity Inspection, PAL AsyncReadQueue, Dev AI Probe
// Observation, and Compiled/Active Module Inventory Types
// (Pure Foundation compatible; zero ai_probe / scene / pal / STL header leaks.)
// ============================================================================

struct ActiveSceneEntityInfo {
    uint64_t uuidHigh = 0u;
    uint64_t uuidLow = 0u;
    uint64_t rawHandle = 0u;
    bool alive = false;
};

struct RuntimeAsyncReadTicket {
    uint64_t session = 0u;
    uint64_t world = 0u;
    uint64_t request = 0u;
    uint64_t version = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return session != 0u && world != 0u && request != 0u;
    }
};

enum class ScriptLevelReadPhase : uint8_t {
    Disabled, Idle, Queued, Reading, Ready, Applied, Failed, Canceled
};

struct ScriptLevelReadStatus {
    ScriptLevelReadPhase phase = ScriptLevelReadPhase::Disabled;
    ErrorCode error = ErrorCode::Ok;
    uint32_t target = 0u;
    uint64_t sequence = 0u;
    uint64_t superseded = 0u;
    RuntimeAsyncReadTicket ticket{};
};

struct RuntimeAsyncReadMetrics {
    uint64_t activeSlots = 0u;
    uint64_t retiredSlots = 0u;
    uint64_t inFlightProducers = 0u;
    uint64_t reservedBytes = 0u;
    uint64_t acceptedCount = 0u;
    uint64_t deliveredCount = 0u;
    uint64_t canceledCount = 0u;
    uint64_t discardedCount = 0u;
    uint64_t lateRetiredDrops = 0u;
    uint64_t rejectedClosed = 0u;
    bool closed = false;
    bool drained = true;
};

enum class DevObservationFaultMode : uint8_t {
    None = 0u,
    FailSubmit = 1u,
    StaleFrameIdOnPoll = 2u,
    StaleWorldEpochOnPoll = 3u,
    FailReadbackOnPoll = 4u,
};

struct DevObservationTicket {
    uint64_t sessionId = 0u;
    uint64_t worldEpoch = 0u;
    uint64_t worldKey = 0u;
    uint64_t requestId = 0u;
    uint64_t submittedFrameId = 0u;
    uint64_t deviceEpoch = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return sessionId != 0u && requestId != 0u;
    }
};

struct DevObservationFrameSummary {
    bool valid = false;
    uint64_t taskId = 0u;
    uint64_t frameId = 0u;
    uint64_t simTick = 0u;
    uint64_t deviceEpoch = 0u;
    uint64_t sessionId = 0u;
    uint64_t worldEpoch = 0u;
    uint64_t worldKey = 0u;
    uint64_t domVersion = 0u;
    uint64_t metricsRevision = 0u;
    uint64_t stateHash = 0u;
    uint64_t runtimeWorldStateHash = 0u;
    uint32_t frozenElementCount = 0u;
    uint32_t pngBytes = 0u;
    uint32_t sourceWidth = 0u;
    uint32_t sourceHeight = 0u;
    uint8_t captureSource = 0u;
    bool gpuReadback = false;
    char buildId[64]{};
};

struct DevObservationStats {
    bool compiled = false;
    bool active = false;
    uint32_t inFlightCaptures = 0u;
    uint64_t completedCaptures = 0u;
    uint64_t canceledCaptures = 0u;
    uint64_t failedCaptures = 0u;
    uint64_t staleCallbacksRejected = 0u;
    uint64_t peakObservationBytes = 0u;
    uint64_t lastFrameId = 0u;
    uint64_t probeWorldEpoch = 0u;
};

struct ActiveModulesReport {
    // 0=Debug, 1=Development, 2=Shipping (matches nova::diag::BuildProfile).
    uint8_t buildProfile = 1u;
    bool shippingProfile = false;
    bool foundation = true;
    bool memoryAccounting = true;
    bool jobSystem = true;
    bool kernel = true;
    bool palHostServices = true;
    bool palAsyncReadQueue = true;
    bool sceneWorld = true;
    bool rhiDevice = false;
    bool shaderLibrary = true;
    bool renderGraph = true;
    bool renderer2D = true;
    bool camera2D = true;
    bool assetManager = true;
    bool localization = true;
    bool inputSystem = true;
    bool uiSystem = false;
    bool uiWindowStack = false;
    bool vfxSystem = true;
    bool scriptHost = false;
    bool diagnostics = true;
    bool debugDrawCompiled = false;
    bool scopedCpuZoneCompiled = false;
    bool aiProbeCompiled = false;
    bool aiProbeActive = false;
    uint32_t workerThreadCount = 0u;
    uint32_t deviceGeneration = 0u;
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    char buildId[64]{};
};

// ============================================================================
// G13 / RFC-0012 Frame Result Protocol, AsyncVFS Producer Hooks, Four Clock
// Domains, and Cross-Frame External Texture View Cache Telemetry
// ============================================================================

enum class RuntimeFrameResultCode : int32_t {
    Failed = 0,
    Presented = 1,
    FrameSlotBusy = 2,
    NoOutput = 3,
};

struct RuntimeFrameResult {
    RuntimeFrameResultCode code = RuntimeFrameResultCode::NoOutput;
    uint64_t frameId = 0u;
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint64_t simTick = 0u;
    uint64_t surfaceVersion = 0u;
    uint32_t deviceGeneration = 0u;
    uint32_t committedSteps = 0u;
    uint8_t firstErrorStage = 0u;
    Error firstError{};
    bool directToDefaultFramebuffer = false;
};

// onSubmit must return success once a producer is in flight. An error means no future
// completion: queued results are revoked, callbacks already pumped cannot be undone.
// onCancel revokes delivery only. The producer must still report completion when stopped.
struct RuntimeAsyncReadProducerHooks {
    void* context = nullptr;
    Result<void> (*onSubmit)(void* ctx, RuntimeAsyncReadTicket ticket, StringView path,
                             uint64_t declaredBytes) noexcept = nullptr;
    void (*onCancel)(void* ctx, RuntimeAsyncReadTicket ticket) noexcept = nullptr;
};

struct ExternalViewCacheStats {
    uint64_t hits = 0u;
    uint64_t creates = 0u;
    uint64_t invalidations = 0u;
    uint64_t reclaims = 0u;
    uint64_t lastGeneration = 0u;
    uint32_t activeCount = 0u;
    uint32_t retiredPendingCount = 0u;
};

struct RuntimeClockState {
    double fixedDt = kDefaultFixedDt;
    float visualDt = 0.0f;
    float uiUnscaledDt = 0.0f;
    float interpolationAlpha = 1.0f;
};

using Runtime2DConfig = ProjectConfig;
using Runtime2DSnapshot = RuntimeSnapshot;

} // namespace nova::runtime2d
