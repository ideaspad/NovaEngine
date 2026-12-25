#pragma once

// Unified C++ source-of-truth Script World Bridge contract (G13 -> G14, RFC-0012 Pillar 6 / WP-11 / WP-12).
//
// Ownership & isolation rules:
//   - Owned exclusively by engine/runtime_2d (G13 / WP-11); read-only for G14 (daScript interpreter + NanoAOT).
//   - Pure Foundation types only (ADR-0012): zero STL containers/strings, zero daScript/RmlUi/RHI-backend/OS headers.
//   - NEVER exposes render-graph handles, RHI device queues, or raw SceneWorld/Component/Texture pointers to scripts.
//   - Same-version internal C++ call boundary (not a cross-language binary ABI).
//
// Borrow & transaction lifetime:
//   - Borrowed exclusively on the Runtime2D owner thread for the duration of one ResetWorld() or StepWorld() call.
//   - Any failing validated operation latches the first error + 1-based opIndex on the context; even if a script
//     ignores a returned error, Runtime2D aborts and rolls back the candidate step with zero partial publication.
//   - During ResetCandidate phase, player input is not consumed and lifecycle switch requests are rejected.
//   - Newly queued entities are referenced by ScriptEntityUuid within the same batch; formal handles are never
//     minted prior to structural commit.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <foundation.hpp>

#include "presentation/contract/commands.hpp"
#include "runtime2d_types.hpp"

namespace nova::runtime2d {

inline constexpr uint32_t kScriptWorldApiVersion = 1u;
inline constexpr uint16_t kScriptPresentationProtocolMajor = nova::presentation::contract::kCommandProtocolMajor;
inline constexpr uint16_t kScriptPresentationProtocolMinor = nova::presentation::contract::kCommandProtocolMinor;
inline constexpr uint64_t kScriptP01CommandProtocolDigest64 = nova::presentation::contract::kCommandProtocolDigest64;
inline constexpr const char* kScriptPresentationProtocolDigestSha256 =
    "9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3";

// One fixed-step input snapshot (TD-017). Window queue depth and script output limits are independent.
inline constexpr uint32_t kScriptMaxUiEventsPerStep = nova::presentation::contract::kMaxInboundUiActionsPerStep;
inline constexpr uint32_t kScriptMaxUiActionNameBytes = 64u;
inline constexpr uint32_t kScriptMaxUiActionArgBytes = 128u;
inline constexpr uint32_t kScriptMaxSceneNameBytes = 48u;

// Frozen V17 per-context per-step output command limits (aligned 1:1 with P01 commands.hpp).
inline constexpr uint32_t kScriptMaxSceneOpsPerStep = nova::presentation::contract::kMaxSceneOpsPerStep;
inline constexpr uint32_t kScriptMaxUiOpsPerStep = nova::presentation::contract::kMaxUiOpsPerStep;
inline constexpr uint32_t kScriptMaxVfxOpsPerStep = nova::presentation::contract::kMaxVfxOpsPerStep;
inline constexpr uint32_t kScriptMaxTotalOpsPerStep = nova::presentation::contract::kMaxTotalOpsPerBatch;
inline constexpr uint32_t kScriptMaxPresentationOpsPerStep = 256u;
inline constexpr uint32_t kScriptMaxBatchPayloadBytes = nova::presentation::contract::kMaxBatchPayloadBytes;
inline constexpr uint32_t kScriptMaxGeometryPointsPerOp = 64u;

static_assert(kScriptMaxUiEventsPerStep == 32u);
static_assert(kScriptMaxSceneOpsPerStep == 1024u);
static_assert(kScriptMaxUiOpsPerStep == 256u);
static_assert(kScriptMaxVfxOpsPerStep == 64u);
static_assert(kScriptMaxTotalOpsPerStep == 2048u);
static_assert(kMaxScriptFields == nova::presentation::contract::kMaxScriptPersistentFields);

// ============================================================================
// Common Identity, Transform & Failure-Latch Types (Zero Raw Handles/Pointers)
// ============================================================================

struct ScriptEntityUuid {
    uint64_t high = 0u;
    uint64_t low = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return high != 0u || low != 0u; }
    [[nodiscard]] constexpr bool operator==(const ScriptEntityUuid& other) const noexcept = default;
    [[nodiscard]] constexpr bool Before(const ScriptEntityUuid& other) const noexcept {
        return high != other.high ? high < other.high : low < other.low;
    }
};

struct ScriptEntityRef {
    uint64_t worldKey = 0u;
    uint64_t handleRaw = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return worldKey != 0u && handleRaw != 0u; }
    [[nodiscard]] constexpr bool operator==(const ScriptEntityRef& other) const noexcept = default;
};

struct ScriptTransform2D {
    float x = 0.0f;
    float y = 0.0f;
    float rotation = 0.0f; // Radians, CCW in 2D world space.
    float scaleX = 1.0f;
    float scaleY = 1.0f;
};

enum class ScriptCallPhase : uint8_t {
    FixedStep = 0u,
    ResetCandidate = 1u,
};

struct ScriptErrorLatch {
    bool hasError = false;
    uint32_t opIndex = 0u; // 1-based operation ordinal within the active call.
    Error firstError{};
};

// ============================================================================
// Group 1: Step, Input Actions, UI Action Events & Candidate RNG
// ============================================================================

struct ScriptStepInfo {
    uint64_t worldKey = 0u;
    uint64_t simTick = 0u;
    double fixedDt = kDefaultFixedDt;
    uint32_t levelId = 1u;
    uint32_t scriptVersion = 1u;
    ScriptCallPhase phase = ScriptCallPhase::FixedStep;
    bool paused = false;
    uint32_t viewportWidth = kDefaultViewportWidth;
    uint32_t viewportHeight = kDefaultViewportHeight;
    float dpr = 1.0f;
};

struct ScriptActionState {
    uint64_t actionId = 0u;
    float x = 0.0f;
    float y = 0.0f;
    bool held = false;
    bool justPressed = false;
    bool justReleased = false;
    bool buffered = false;
};

struct ScriptPointerState {
    uint64_t pointerId = 0u;
    float logicalX = 0.0f;
    float logicalY = 0.0f;
    float worldX = 0.0f;
    float worldY = 0.0f;
    float wheelDeltaX = 0.0f;
    float wheelDeltaY = 0.0f;
    bool primaryDown = false;
    bool primaryJustPressed = false;
    bool secondaryDown = false;
    bool secondaryJustPressed = false;
    bool middleDown = false;
    bool hovered = false;
    bool isTouch = false;
    bool active = false;
};

struct ScriptUiActionEvent {
    uint64_t sequence = 0u;
    uint32_t actionId = 0u;
    char windowId[kScriptMaxUiActionNameBytes]{};
    char actionName[kScriptMaxUiActionNameBytes]{};
    char sourceId[kScriptMaxUiActionNameBytes]{};
    char argUtf8[kScriptMaxUiActionArgBytes]{};
};

// ============================================================================
// Group 2: Scene & Entities (UUID Lookup, Step-Start Snapshot, Queued Commands)
// ============================================================================

struct ScriptEntitySnapshot {
    ScriptEntityRef ref{};
    ScriptEntityUuid uuid{};
    ScriptEntityUuid parentUuid{};
    uint32_t kind = 0u;
    uint32_t flags = 0u;
    ScriptTransform2D local{};
    ScriptTransform2D world{};
    float vx = 0.0f;
    float vy = 0.0f;
    float width = 24.0f;
    float height = 24.0f;
    int32_t hp = 100;
    int64_t custom[4]{};
    bool alive = false;
    bool active = true;
    uint32_t layerMask = 1u;
    bool hasWorldAabb = false;
    double aabbMinX = 0.0;
    double aabbMinY = 0.0;
    double aabbMaxX = 0.0;
    double aabbMaxY = 0.0;
};

struct ScriptSpawnEntityDesc {
    ScriptEntityUuid uuid{};
    ScriptEntityUuid parentUuid{}; // Zero UUID spawns at world root; may refer to an earlier spawn in the same batch.
    uint32_t kind = 0u;
    uint32_t flags = 0u;
    ScriptTransform2D local{}; // Rotation in radians.
    float width = 24.0f;
    float height = 24.0f;
    int32_t hp = 100;
    int64_t custom[4]{};
};

struct ScriptEntityPropsPatch {
    uint32_t kind = 0u;
    uint32_t flags = 0u;
    float vx = 0.0f;
    float vy = 0.0f;
    float width = 24.0f;
    float height = 24.0f;
    int32_t hp = 100;
    int64_t custom[4]{};
};

// ============================================================================
// Group 3: Presentation & Feedback (Sprites, Atlas, Sampler, Blend, Camera, VFX)
// ============================================================================

enum class ScriptShapeKind : uint8_t {
    Sprite = 0u,
    SdfRect = 1u,
};

enum class ScriptBlendMode : uint8_t {
    Alpha = 0u,
    Opaque = 1u,
    Additive = 2u,
    PremultipliedAlpha = 3u,
    Multiply = 4u,
};

enum class ScriptSamplerMode : uint8_t {
    Linear = 0u,
    Nearest = 1u,
};

struct ScriptSpriteVisualDesc {
    // 0 selects the built-in default sprite/white texture; non-zero must be a declared project texture/atlas ID.
    uint64_t textureAssetId = 0u;
    // Selects a declared tile when the project PNG has a tile table. Explicit UVs override it.
    uint32_t atlasTileIndex = 0u;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
    bool useExplicitUv = false;
    uint32_t colorRgba = 0xFFFFFFFFu;
    ScriptShapeKind shape = ScriptShapeKind::Sprite;
    ScriptBlendMode blend = ScriptBlendMode::Alpha;
    ScriptSamplerMode sampler = ScriptSamplerMode::Linear;
    float cornerRadius = 0.0f; // Non-negative logical px radius for SdfRect.
    uint32_t materialSlotId = 0u; // 0 = built-in 2D material; non-zero = declared custom 2D fragment material slot.
    float zOrder = 0.0f;
    int32_t sortLayer = 0;
    bool visible = true;
};

struct ScriptCameraRequest {
    float x = 0.0f;
    float y = 0.0f;
    float zoom = 1.0f;
    float rotation = 0.0f; // Radians.
    bool setPosition = false;
    bool setZoom = false;
    bool setRotation = false;
    bool snapImmediate = false;
};

struct ScriptVfxEventRequest {
    // 0 targets the active default emitter if configured; non-zero must be a declared project VFX asset ID.
    // Fixed step only. x/y are a local point when a UUID is supplied, otherwise a world point.
    // The attachment is sampled once, after candidate scene refresh. A non-zero ID requires an
    // immediate NEF1 burst with matching count and default direction, scale and tint. Its receipt
    // carries the instance handle without consuming a script-local reference.
    uint64_t effectAssetId = 0u;
    ScriptEntityUuid attachEntityUuid{};
    float x = 0.0f;
    float y = 0.0f;
    float dirX = 0.0f;
    float dirY = 0.0f;
    uint32_t burstCount = 0u;
    uint32_t tintRgba = 0xFFFFFFFFu;
    float scale = 1.0f;
};

// ============================================================================
// Group 4: Persistent Instance Fields & UI Data / Window / Locale Requests
// ============================================================================

enum class ScriptUiWindowCommandKind : uint8_t {
    Push = 0u,
    Pop = 1u,
    Close = 2u,
    PopTo = 3u,
};

struct ScriptUiWindowCommand {
    ScriptUiWindowCommandKind kind = ScriptUiWindowCommandKind::Push;
    UiLayerMode layerMode = UiLayerMode::Overlay;
    StringView windowId{};
    StringView rmlAssetOrContent{};
    StringView styleAssetOrContent{};
    StringView defaultFocusElementId{};
    StringView backdropElementId{};
    bool isInlineRml = false;
    bool isInlineStyle = false;
    bool handleBackAction = true;
    bool closeOnBackdropClick = false;
};

// ============================================================================
// Group 5: Level & Lifecycle Requests
// ============================================================================

enum class ScriptLifecycleRequestKind : uint8_t {
    None = 0u,
    LoadLevel = 1u,
    Restart = 2u,
    SetPaused = 3u,
};

struct ScriptLifecycleRequest {
    ScriptLifecycleRequestKind kind = ScriptLifecycleRequestKind::None;
    uint32_t targetLevelId = 0u;
    char targetSceneName[kScriptMaxSceneNameBytes]{};
    bool pauseState = false;
};

// ============================================================================
// Group 6 (P21): Unified Presentation Operation Table, First-Error & Wire Codec
// Aligned with nova::presentation::contract (P01) & tools/binding_generator/presentation_ops.py
// ============================================================================

enum class ScriptOpFamily : uint8_t {
    CoreWorld = 0u,
    CreateAssemble = 1u,
    CharacterSkill = 2u,
    PropertyDraw = 3u,
    CameraRtUi = 4u,
    StopRecycle = 5u,
};

enum class ScriptOpBudgetDomain : uint8_t {
    Other = 0u,
    Scene = 1u,
    Ui = 2u,
    Vfx = 3u,
};

enum class ScriptUnifiedOpCode : uint16_t {
    None = 0u,
    // Core World / Scene / UI / Field / Lifecycle (1..15)
    SpawnEntity = 1u,
    DestroyEntity = 2u,
    SetParent = 3u,
    SetLocalTransform = 4u,
    SetEntityProps = 5u,
    StageSpriteVisual = 6u,
    StageCameraRequest = 7u,
    StageVfxEvent = 8u,
    WriteField = 9u,
    StageUiBind = 10u,
    StageUiWindow = 11u,
    StageLocaleSwitch = 12u,
    RequestLevelSwitch = 13u,
    RequestRestart = 14u,
    RequestSetPaused = 15u,
    // Family 1: Create & Assemble (16..25)
    PresPrefabPrewarm = 16u,
    PresPrefabInstantiate = 17u,
    PresPrefabPatch = 18u,
    PresComponentAdd = 19u,
    PresComponentEnable = 20u,
    PresComponentSetParent = 21u,
    PresComponentRemove = 22u,
    PresSpriteBind = 23u,
    PresOrderSetGroup = 24u,
    PresOrderInsertAtSlot = 25u,
    // Family 2: Character & Skill (26..35)
    PresEffectPlay = 26u,
    PresEffectBurst = 27u,
    PresSpinePlayTrack = 28u,
    PresSpineSetSkin = 29u,
    PresSpineBindSocket = 30u,
    PresSpineSplitSlot = 31u,
    PresTimeSetRate = 32u,
    PresTimePause = 33u,
    PresTimeRestart = 34u,
    PresTimeSubscribe = 35u,
    // Family 3: Property & Draw (36..49)
    PresMaterialSetParam = 36u,
    PresMaterialClearParam = 37u,
    PresTweenSequence = 38u,
    PresTweenControl = 39u,
    PresGeometrySetPoints = 40u,
    PresGeometryAttachEndpoints = 41u,
    PresDrawBegin = 42u,
    PresDrawSector = 43u,
    PresDrawPolyline = 44u,
    PresDrawEnd = 45u,
    PresMaskPush = 46u,
    PresMaskBind = 47u,
    PresMaskPop = 48u,
    PresQualityRequestTier = 49u,
    // Family 4: Camera, RT & UI (50..58)
    PresCameraFollow = 50u,
    PresCameraShake = 51u,
    PresCameraParallax = 52u,
    PresTargetCreate = 53u,
    PresTargetRoute = 54u,
    PresTargetReadAsync = 55u,
    PresUiBindImage = 56u,
    PresUiBindVisual = 57u,
    PresUiUnbind = 58u,
    // Family 5: Stop & Recycle (59..64)
    PresEffectDetach = 59u,
    PresEffectStopEmission = 60u,
    PresEffectRelease = 61u,
    PresGeometryStopSampling = 62u,
    PresTargetRelease = 63u,
    PresScopeRetire = 64u,
};

inline constexpr uint16_t kScriptMaxUnifiedOpCode = 64u;

[[nodiscard]] constexpr bool IsValidUnifiedOpCode(uint16_t raw) noexcept {
    return raw >= 1u && raw <= kScriptMaxUnifiedOpCode;
}

[[nodiscard]] constexpr ScriptOpFamily GetUnifiedOpFamily(ScriptUnifiedOpCode op) noexcept {
    const uint16_t code = static_cast<uint16_t>(op);
    if (code >= 1u && code <= 15u) return ScriptOpFamily::CoreWorld;
    if (code >= 16u && code <= 25u) return ScriptOpFamily::CreateAssemble;
    if (code >= 26u && code <= 35u) return ScriptOpFamily::CharacterSkill;
    if (code >= 36u && code <= 49u) return ScriptOpFamily::PropertyDraw;
    if (code >= 50u && code <= 58u) return ScriptOpFamily::CameraRtUi;
    if (code >= 59u && code <= 64u) return ScriptOpFamily::StopRecycle;
    return ScriptOpFamily::CoreWorld;
}

[[nodiscard]] constexpr ScriptOpBudgetDomain GetUnifiedOpBudgetDomain(ScriptUnifiedOpCode op) noexcept {
    switch (op) {
        case ScriptUnifiedOpCode::SpawnEntity:
        case ScriptUnifiedOpCode::DestroyEntity:
        case ScriptUnifiedOpCode::SetParent:
        case ScriptUnifiedOpCode::SetLocalTransform:
        case ScriptUnifiedOpCode::SetEntityProps:
        case ScriptUnifiedOpCode::StageSpriteVisual:
        case ScriptUnifiedOpCode::PresPrefabPrewarm:
        case ScriptUnifiedOpCode::PresPrefabInstantiate:
        case ScriptUnifiedOpCode::PresPrefabPatch:
        case ScriptUnifiedOpCode::PresComponentAdd:
        case ScriptUnifiedOpCode::PresComponentEnable:
        case ScriptUnifiedOpCode::PresComponentSetParent:
        case ScriptUnifiedOpCode::PresComponentRemove:
        case ScriptUnifiedOpCode::PresSpriteBind:
        case ScriptUnifiedOpCode::PresOrderSetGroup:
        case ScriptUnifiedOpCode::PresOrderInsertAtSlot:
        case ScriptUnifiedOpCode::PresSpinePlayTrack:
        case ScriptUnifiedOpCode::PresSpineSetSkin:
        case ScriptUnifiedOpCode::PresSpineBindSocket:
        case ScriptUnifiedOpCode::PresSpineSplitSlot:
        case ScriptUnifiedOpCode::PresMaterialSetParam:
        case ScriptUnifiedOpCode::PresMaterialClearParam:
        case ScriptUnifiedOpCode::PresTweenSequence:
        case ScriptUnifiedOpCode::PresTweenControl:
        case ScriptUnifiedOpCode::PresGeometrySetPoints:
        case ScriptUnifiedOpCode::PresGeometryAttachEndpoints:
        case ScriptUnifiedOpCode::PresMaskPush:
        case ScriptUnifiedOpCode::PresMaskBind:
        case ScriptUnifiedOpCode::PresMaskPop:
        case ScriptUnifiedOpCode::PresGeometryStopSampling:
            return ScriptOpBudgetDomain::Scene;
        case ScriptUnifiedOpCode::StageUiBind:
        case ScriptUnifiedOpCode::StageUiWindow:
        case ScriptUnifiedOpCode::StageLocaleSwitch:
        case ScriptUnifiedOpCode::PresUiBindImage:
        case ScriptUnifiedOpCode::PresUiBindVisual:
        case ScriptUnifiedOpCode::PresUiUnbind:
            return ScriptOpBudgetDomain::Ui;
        case ScriptUnifiedOpCode::StageVfxEvent:
        case ScriptUnifiedOpCode::PresEffectPlay:
        case ScriptUnifiedOpCode::PresEffectBurst:
        case ScriptUnifiedOpCode::PresEffectDetach:
        case ScriptUnifiedOpCode::PresEffectStopEmission:
        case ScriptUnifiedOpCode::PresEffectRelease:
            return ScriptOpBudgetDomain::Vfx;
        default:
            return ScriptOpBudgetDomain::Other;
    }
}

[[nodiscard]] constexpr bool UnifiedOpCreatesLocalRef(ScriptUnifiedOpCode op) noexcept {
    return op == ScriptUnifiedOpCode::PresPrefabInstantiate || op == ScriptUnifiedOpCode::PresEffectPlay ||
           op == ScriptUnifiedOpCode::PresSpineBindSocket || op == ScriptUnifiedOpCode::PresTweenSequence ||
           op == ScriptUnifiedOpCode::PresTargetCreate;
}

// 1:1 mapping from P21 ScriptUnifiedOpCode (1..64) to P01 frozen CommandOpCode (commands.hpp).
[[nodiscard]] constexpr nova::presentation::contract::CommandOpCode MapUnifiedOpToContractOp(
    ScriptUnifiedOpCode op) noexcept {
    using C = nova::presentation::contract::CommandOpCode;
    switch (op) {
        case ScriptUnifiedOpCode::SpawnEntity: return C::SceneSpawnEntity;
        case ScriptUnifiedOpCode::DestroyEntity: return C::SceneDestroyEntity;
        case ScriptUnifiedOpCode::SetParent: return C::SceneSetParent;
        case ScriptUnifiedOpCode::SetLocalTransform: return C::SceneSetLocalTransform;
        case ScriptUnifiedOpCode::SetEntityProps: return C::SceneSetEntityProps;
        case ScriptUnifiedOpCode::StageSpriteVisual: return C::SpriteSetStyle;
        case ScriptUnifiedOpCode::StageCameraRequest: return C::CameraSetRequest;
        case ScriptUnifiedOpCode::StageVfxEvent: return C::VfxPlay;
        case ScriptUnifiedOpCode::WriteField: return C::ScriptWriteFieldI64;
        case ScriptUnifiedOpCode::StageUiBind: return C::UiBindInt32;
        case ScriptUnifiedOpCode::StageUiWindow: return C::UiWindowCommand;
        case ScriptUnifiedOpCode::StageLocaleSwitch: return C::UiLocaleSwitch;
        case ScriptUnifiedOpCode::RequestLevelSwitch: return C::LifecycleLoadLevel;
        case ScriptUnifiedOpCode::RequestRestart: return C::LifecycleRestart;
        case ScriptUnifiedOpCode::RequestSetPaused: return C::LifecycleSetPaused;
        case ScriptUnifiedOpCode::PresPrefabPrewarm: return C::PrefabPrewarm;
        case ScriptUnifiedOpCode::PresPrefabInstantiate: return C::PrefabInstantiate;
        case ScriptUnifiedOpCode::PresPrefabPatch: return C::PrefabPatch;
        case ScriptUnifiedOpCode::PresComponentAdd: return C::ComponentAdd;
        case ScriptUnifiedOpCode::PresComponentEnable: return C::ComponentSetEnabled;
        case ScriptUnifiedOpCode::PresComponentSetParent: return C::SceneSetParent;
        case ScriptUnifiedOpCode::PresComponentRemove: return C::ComponentRemove;
        case ScriptUnifiedOpCode::PresSpriteBind: return C::SpriteBind;
        case ScriptUnifiedOpCode::PresOrderSetGroup: return C::SortingSetGroup;
        case ScriptUnifiedOpCode::PresOrderInsertAtSlot: return C::SortingInsertAtSlot;
        case ScriptUnifiedOpCode::PresEffectPlay: return C::VfxPlay;
        case ScriptUnifiedOpCode::PresEffectBurst: return C::VfxBurst;
        case ScriptUnifiedOpCode::PresSpinePlayTrack: return C::SpinePlayTrack;
        case ScriptUnifiedOpCode::PresSpineSetSkin: return C::SpineSetSkin;
        case ScriptUnifiedOpCode::PresSpineBindSocket: return C::SpineBindSocket;
        case ScriptUnifiedOpCode::PresSpineSplitSlot: return C::SpineSplitSlot;
        case ScriptUnifiedOpCode::PresTimeSetRate: return C::TimeSetRate;
        case ScriptUnifiedOpCode::PresTimePause: return C::TimePause;
        case ScriptUnifiedOpCode::PresTimeRestart: return C::TimeRestart;
        case ScriptUnifiedOpCode::PresTimeSubscribe: return C::TimeSubscribe;
        case ScriptUnifiedOpCode::PresMaterialSetParam: return C::MaterialSetParam;
        case ScriptUnifiedOpCode::PresMaterialClearParam: return C::MaterialClearParam;
        case ScriptUnifiedOpCode::PresTweenSequence: return C::TweenSequence;
        case ScriptUnifiedOpCode::PresTweenControl: return C::TweenSeek;
        case ScriptUnifiedOpCode::PresGeometrySetPoints: return C::GeometrySetPoints;
        case ScriptUnifiedOpCode::PresGeometryAttachEndpoints: return C::GeometryAttachEndpoints;
        case ScriptUnifiedOpCode::PresDrawBegin: return C::DynamicDrawBegin;
        case ScriptUnifiedOpCode::PresDrawSector: return C::DynamicDrawSector;
        case ScriptUnifiedOpCode::PresDrawPolyline: return C::DynamicDrawPolyline;
        case ScriptUnifiedOpCode::PresDrawEnd: return C::DynamicDrawEnd;
        case ScriptUnifiedOpCode::PresMaskPush: return C::MaskPush;
        case ScriptUnifiedOpCode::PresMaskBind: return C::MaskBind;
        case ScriptUnifiedOpCode::PresMaskPop: return C::MaskPop;
        case ScriptUnifiedOpCode::PresQualityRequestTier: return C::QualityRequestTier;
        case ScriptUnifiedOpCode::PresCameraFollow: return C::CameraFollow;
        case ScriptUnifiedOpCode::PresCameraShake: return C::CameraShake;
        case ScriptUnifiedOpCode::PresCameraParallax: return C::CameraParallax;
        case ScriptUnifiedOpCode::PresTargetCreate: return C::RenderTargetCreate;
        case ScriptUnifiedOpCode::PresTargetRoute: return C::RenderTargetRoute;
        case ScriptUnifiedOpCode::PresTargetReadAsync: return C::RenderTargetReadAsync;
        case ScriptUnifiedOpCode::PresUiBindImage: return C::RmlUiBindImage;
        case ScriptUnifiedOpCode::PresUiBindVisual: return C::RmlUiBindVisual;
        case ScriptUnifiedOpCode::PresUiUnbind: return C::RmlUiUnbind;
        case ScriptUnifiedOpCode::PresEffectDetach: return C::VfxDetach;
        case ScriptUnifiedOpCode::PresEffectStopEmission: return C::VfxStopEmission;
        case ScriptUnifiedOpCode::PresEffectRelease: return C::VfxRelease;
        case ScriptUnifiedOpCode::PresGeometryStopSampling: return C::GeometryStopSampling;
        case ScriptUnifiedOpCode::PresTargetRelease: return C::RenderTargetRelease;
        case ScriptUnifiedOpCode::PresScopeRetire: return C::LifecycleRetireScope;
        default: return C::Invalid;
    }
}

[[nodiscard]] constexpr bool VerifyAllUnifiedOpsMapToP01Contract() noexcept {
    for (uint16_t raw = 1u; raw <= kScriptMaxUnifiedOpCode; ++raw) {
        const auto mapped = MapUnifiedOpToContractOp(static_cast<ScriptUnifiedOpCode>(raw));
        if (mapped == nova::presentation::contract::CommandOpCode::Invalid) {
            return false;
        }
        if (nova::presentation::contract::FindCommandOp(mapped) == nullptr) {
            return false;
        }
    }
    return true;
}

static_assert(VerifyAllUnifiedOpsMapToP01Contract(), "Every P21 unified op must map to a frozen P01 CommandOpCode");

[[nodiscard]] constexpr ErrorCode ContractErrorToErrorCode(nova::presentation::contract::ContractError c) noexcept {
    const uint16_t raw = static_cast<uint16_t>(c);
    if (raw <= static_cast<uint16_t>(ErrorCode::BufferTooSmall)) {
        return static_cast<ErrorCode>(raw);
    }
    return ErrorCode::InternalError;
}

[[nodiscard]] constexpr nova::presentation::contract::ContractError ErrorCodeToContractError(ErrorCode e) noexcept {
    const uint16_t raw = static_cast<uint16_t>(e);
    if (raw <= static_cast<uint16_t>(nova::presentation::contract::ContractError::BufferTooSmall)) {
        return static_cast<nova::presentation::contract::ContractError>(raw);
    }
    return nova::presentation::contract::ContractError::InternalError;
}

// Flat, trivially-copyable, zero-pointer presentation command payload shared identically
// between the daScript Interpreter bridge and NanoAOT host replay (ADR-0012 compliant).
struct ScriptPresentationCmd {
    ScriptUnifiedOpCode opcode = ScriptUnifiedOpCode::None;
    uint16_t flags = 0u;
    uint32_t targetLocalRef = 0u;    // 0 = none/global, 1..createdLocalRefs = earlier item in same batch
    uint32_t secondaryLocalRef = 0u; // parent/host/start/target ref in same batch
    uint32_t auxLocalRef = 0u;       // end endpoint ref in same batch
    uint64_t assetGuid = 0u;         // Non-zero 64-bit AssetGUID for asset-bearing ops
    uint64_t uuidHigh = 0u;
    uint64_t uuidLow = 0u;
    uint64_t keyA = 0u;              // componentLocalKey / socketKey / slotKey / windowLeaseId / scopeId / eventKey
    uint64_t keyB = 0u;              // fieldStableId / animKey / skinKey / subscriptionKey / componentTypeGuid
    uint64_t valueBits = 0u;         // raw 64-bit value / requestTag
    uint32_t u32A = 0u;              // groupId / trackIndex / timeDomain / materialSlotId / cameraId / width / playGen
    uint32_t u32B = 0u;              // axisMode / burstCount / valueType / easeKind / height / format / bindingGen
    uint32_t u32C = 0u;              // colorRgba / segments / pointCount / tierId / layerId
    int32_t i32A = 0;                // order / splitOrder / layerOrder
    float f0 = 0.0f;                 // x / x0 / v0 / fromValue / radius / rate / damping / amplitude / factorX
    float f1 = 0.0f;                 // y / y0 / v1 / toValue / facingRad / durationSec / factorY
    float f2 = 0.0f;                 // scaleX / scale / x1 / v2 / angleRad / mixDurationSec / softEdge
    float f3 = 0.0f;                 // scaleY / y1 / v3 / width / seekTimeSec
};

static_assert(std::is_trivially_copyable_v<ScriptPresentationCmd>);
static_assert(std::is_standard_layout_v<ScriptPresentationCmd>);

inline constexpr size_t kScriptPresentationCmdWireBytes = 104u;

// Canonical little-endian wire encoding (no struct padding copied, -0.0f canonicalized to +0.0f).
[[nodiscard]] inline bool EncodePresentationCmdLe(const ScriptPresentationCmd& cmd,
                                                  uint8_t* outBuf,
                                                  size_t capacity,
                                                  size_t offset) noexcept {
    using namespace nova::presentation::contract;
    if (outBuf == nullptr || CheckByteRange(capacity, offset, kScriptPresentationCmdWireBytes) != RangeCheckStatus::Ok) {
        return false;
    }
    if (!IsFiniteF32(cmd.f0) || !IsFiniteF32(cmd.f1) || !IsFiniteF32(cmd.f2) || !IsFiniteF32(cmd.f3)) {
        return false;
    }
    uint64_t wireValueBits = cmd.valueBits;
    if (cmd.opcode == ScriptUnifiedOpCode::PresDrawSector || cmd.opcode == ScriptUnifiedOpCode::PresDrawPolyline) {
        if (cmd.valueBits > UINT32_MAX) {
            return false;
        }
        const float packedF = BitsToF32(static_cast<uint32_t>(cmd.valueBits));
        if (!IsFiniteF32(packedF)) {
            return false;
        }
        wireValueBits = static_cast<uint64_t>(F32ToBits(packedF));
    }
    uint8_t* p = outBuf + offset;
    WriteLe16(p + 0u, static_cast<uint16_t>(cmd.opcode));
    WriteLe16(p + 2u, cmd.flags);
    WriteLe32(p + 4u, cmd.targetLocalRef);
    WriteLe32(p + 8u, cmd.secondaryLocalRef);
    WriteLe32(p + 12u, cmd.auxLocalRef);
    WriteLe64(p + 16u, cmd.assetGuid);
    WriteLe64(p + 24u, cmd.uuidHigh);
    WriteLe64(p + 32u, cmd.uuidLow);
    WriteLe64(p + 40u, cmd.keyA);
    WriteLe64(p + 48u, cmd.keyB);
    WriteLe64(p + 56u, wireValueBits);
    WriteLe32(p + 64u, cmd.u32A);
    WriteLe32(p + 68u, cmd.u32B);
    WriteLe32(p + 72u, cmd.u32C);
    WriteLeI32(p + 76u, cmd.i32A);
    WriteLeF32(p + 80u, cmd.f0);
    WriteLeF32(p + 84u, cmd.f1);
    WriteLeF32(p + 88u, cmd.f2);
    WriteLeF32(p + 92u, cmd.f3);
    // Explicit zeroed 8-byte trailer reserved for future aligned checksums; never leaks padding.
    WriteLe64(p + 96u, 0u);
    return true;
}

[[nodiscard]] inline bool DecodePresentationCmdLe(const uint8_t* buf,
                                                  size_t size,
                                                  size_t offset,
                                                  ScriptPresentationCmd& outCmd) noexcept {
    using namespace nova::presentation::contract;
    if (buf == nullptr || CheckByteRange(size, offset, kScriptPresentationCmdWireBytes) != RangeCheckStatus::Ok) {
        return false;
    }
    const uint8_t* p = buf + offset;
    const uint16_t rawOp = ReadLe16(p + 0u);
    if (!IsValidUnifiedOpCode(rawOp) || ReadLe64(p + 96u) != 0u) {
        return false;
    }
    const float f0 = ReadLeF32(p + 80u);
    const float f1 = ReadLeF32(p + 84u);
    const float f2 = ReadLeF32(p + 88u);
    const float f3 = ReadLeF32(p + 92u);
    if (!IsFiniteF32(f0) || !IsFiniteF32(f1) || !IsFiniteF32(f2) || !IsFiniteF32(f3)) {
        return false;
    }
    ScriptPresentationCmd cmd{};
    cmd.opcode = static_cast<ScriptUnifiedOpCode>(rawOp);
    cmd.flags = ReadLe16(p + 2u);
    cmd.targetLocalRef = ReadLe32(p + 4u);
    cmd.secondaryLocalRef = ReadLe32(p + 8u);
    cmd.auxLocalRef = ReadLe32(p + 12u);
    cmd.assetGuid = ReadLe64(p + 16u);
    cmd.uuidHigh = ReadLe64(p + 24u);
    cmd.uuidLow = ReadLe64(p + 32u);
    cmd.keyA = ReadLe64(p + 40u);
    cmd.keyB = ReadLe64(p + 48u);
    cmd.valueBits = ReadLe64(p + 56u);
    if (cmd.opcode == ScriptUnifiedOpCode::PresDrawSector || cmd.opcode == ScriptUnifiedOpCode::PresDrawPolyline) {
        if (cmd.valueBits > UINT32_MAX) {
            return false;
        }
        const float packedF = BitsToF32(static_cast<uint32_t>(cmd.valueBits));
        if (!IsFiniteF32(packedF)) {
            return false;
        }
        cmd.valueBits = static_cast<uint64_t>(F32ToBits(packedF));
    }
    cmd.u32A = ReadLe32(p + 64u);
    cmd.u32B = ReadLe32(p + 68u);
    cmd.u32C = ReadLe32(p + 72u);
    cmd.i32A = ReadLeI32(p + 76u);
    cmd.f0 = f0;
    cmd.f1 = f1;
    cmd.f2 = f2;
    cmd.f3 = f3;
    outCmd = cmd;
    return true;
}

// Shared value precheck executed identically BEFORE appending in both Interpreter & NanoAOT.
[[nodiscard]] inline bool ValidateScale2D(float sx, float sy) noexcept {
    return isfinite(sx) != 0 && isfinite(sy) != 0 && sx != 0.0f && sy != 0.0f;
}

[[nodiscard]] inline bool ValidatePositiveFinite(float v) noexcept {
    return isfinite(v) != 0 && v > 0.0f;
}

[[nodiscard]] inline bool ValidateNonNegativeFinite(float v) noexcept {
    return isfinite(v) != 0 && v >= 0.0f;
}

[[nodiscard]] inline bool ValidateBatchLocalRef(uint32_t localRef, uint32_t createdLocalCount, bool allowZero) noexcept {
    if (localRef == 0u) {
        return allowZero;
    }
    return localRef <= createdLocalCount;
}

[[nodiscard]] inline nova::presentation::contract::FirstError ValidatePresentationCommand(
    const ScriptPresentationCmd& cmd,
    uint32_t opIndex1Based,
    uint32_t createdLocalCount) noexcept {
    using namespace nova::presentation::contract;
    const uint16_t rawOp = static_cast<uint16_t>(cmd.opcode);
    if (rawOp < 16u || rawOp > kScriptMaxUnifiedOpCode) {
        return FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, opIndex1Based,
                                UINT32_MAX, 0u, cmd.assetGuid, rawOp);
    }
    if (!IsFiniteF32(cmd.f0) || !IsFiniteF32(cmd.f1) || !IsFiniteF32(cmd.f2) || !IsFiniteF32(cmd.f3)) {
        return FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, opIndex1Based,
                                UINT32_MAX, 0u, cmd.assetGuid, rawOp);
    }

    auto badArg = [&](uint64_t fieldId = 0u) noexcept {
        return FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, opIndex1Based,
                                UINT32_MAX, 0u, cmd.assetGuid, fieldId);
    };

    switch (cmd.opcode) {
        case ScriptUnifiedOpCode::PresPrefabPrewarm:
            if (cmd.assetGuid == 0u) return badArg(1u);
            break;
        case ScriptUnifiedOpCode::PresPrefabInstantiate:
            if (cmd.assetGuid == 0u) return badArg(1u);
            if (cmd.uuidHigh == 0u && cmd.uuidLow == 0u) return badArg(2u);
            if (!ValidateBatchLocalRef(cmd.secondaryLocalRef, createdLocalCount, true)) return badArg(3u);
            if (!ValidateScale2D(cmd.f2, cmd.f3)) return badArg(4u);
            break;
        case ScriptUnifiedOpCode::PresPrefabPatch:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u || cmd.keyB == 0u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresComponentAdd:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyB == 0u || cmd.keyA == 0u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresComponentEnable:
        case ScriptUnifiedOpCode::PresComponentRemove:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresComponentSetParent:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (!ValidateBatchLocalRef(cmd.secondaryLocalRef, createdLocalCount, true)) return badArg(2u);
            if (cmd.secondaryLocalRef != 0u && cmd.targetLocalRef == cmd.secondaryLocalRef) return badArg(3u);
            break;
        case ScriptUnifiedOpCode::PresSpriteBind:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u || cmd.assetGuid == 0u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresOrderSetGroup:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.u32B > 3u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresOrderInsertAtSlot:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (!ValidateBatchLocalRef(cmd.secondaryLocalRef, createdLocalCount, false)) return badArg(2u);
            if (cmd.keyA == 0u || cmd.keyA > UINT32_MAX || cmd.targetLocalRef == cmd.secondaryLocalRef) return badArg(3u);
            break;
        case ScriptUnifiedOpCode::PresEffectPlay:
            // All effects MUST use non-zero AssetGUID and strictly positive finite scale.
            if (cmd.assetGuid == 0u) return badArg(1u);
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, true)) return badArg(2u);
            if (!ValidatePositiveFinite(cmd.f2)) return badArg(3u);
            if (cmd.u32A > static_cast<uint32_t>(ClockDomain::InstanceLocal)) return badArg(4u);
            break;
        case ScriptUnifiedOpCode::PresEffectBurst:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.u32A == 0u || !ValidatePositiveFinite(cmd.f2)) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresSpinePlayTrack: {
            const bool hasExplicitUuid = (cmd.uuidHigh != 0u || cmd.uuidLow != 0u);
            if (hasExplicitUuid ? (cmd.targetLocalRef != 0u)
                                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
                return badArg(1u);
            }
            if (cmd.keyB == 0u || cmd.keyB > UINT32_MAX || cmd.keyA != 0u || cmd.u32A >= 16u ||
                (cmd.flags & static_cast<uint16_t>(~3u)) != 0u || !ValidateNonNegativeFinite(cmd.f2)) {
                return badArg(2u);
            }
            break;
        }
        case ScriptUnifiedOpCode::PresSpineSetSkin: {
            const bool hasExplicitUuid = (cmd.uuidHigh != 0u || cmd.uuidLow != 0u);
            if (hasExplicitUuid ? (cmd.targetLocalRef != 0u)
                                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
                return badArg(1u);
            }
            if (cmd.flags == 0u) {
                if (cmd.keyB == 0u || cmd.keyB > UINT32_MAX || cmd.keyA != 0u) return badArg(2u);
            } else if (cmd.flags <= 4u) {
                const uint32_t layers[4] = {
                    static_cast<uint32_t>(cmd.keyB & UINT64_C(0xFFFFFFFF)),
                    static_cast<uint32_t>((cmd.keyB >> 32u) & UINT64_C(0xFFFFFFFF)),
                    static_cast<uint32_t>(cmd.keyA & UINT64_C(0xFFFFFFFF)),
                    static_cast<uint32_t>((cmd.keyA >> 32u) & UINT64_C(0xFFFFFFFF)),
                };
                for (uint32_t l = 0u; l < 4u; ++l) {
                    if (l < cmd.flags && layers[l] == 0u) return badArg(2u);
                    if (l >= cmd.flags && layers[l] != 0u) return badArg(2u);
                }
            } else {
                return badArg(2u);
            }
            break;
        }
        case ScriptUnifiedOpCode::PresSpineBindSocket: {
            const bool hasExplicitUuid = (cmd.uuidHigh != 0u || cmd.uuidLow != 0u);
            if (hasExplicitUuid ? (cmd.targetLocalRef != 0u)
                                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
                return badArg(1u);
            }
            if (cmd.keyA == 0u || cmd.keyA > UINT32_MAX || cmd.keyB != 0u) return badArg(2u);
            break;
        }
        case ScriptUnifiedOpCode::PresSpineSplitSlot: {
            const bool hasExplicitUuid = (cmd.uuidHigh != 0u || cmd.uuidLow != 0u);
            if (hasExplicitUuid ? (cmd.targetLocalRef != 0u)
                                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
                return badArg(1u);
            }
            if (cmd.keyA == 0u || cmd.keyA > UINT32_MAX || cmd.keyB != 0u) return badArg(2u);
            break;
        }
        case ScriptUnifiedOpCode::PresTimeSetRate:
            // Forbid rewriting SimulationFixed or MonotonicWall clock domains from presentation scripts.
            if (cmd.u32A <= static_cast<uint32_t>(ClockDomain::SimulationFixed) ||
                cmd.u32A > static_cast<uint32_t>(ClockDomain::InstanceLocal)) {
                return FirstError::Make(ContractError::InvalidState, ErrorStage::SemanticValidate, opIndex1Based,
                                        UINT32_MAX, 0u, 0u, 1u);
            }
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, true)) return badArg(2u);
            if (!ValidateNonNegativeFinite(cmd.f0)) return badArg(3u);
            break;
        case ScriptUnifiedOpCode::PresTimePause:
        case ScriptUnifiedOpCode::PresTimeRestart:
            if (cmd.u32A <= static_cast<uint32_t>(ClockDomain::SimulationFixed) ||
                cmd.u32A > static_cast<uint32_t>(ClockDomain::InstanceLocal)) {
                return FirstError::Make(ContractError::InvalidState, ErrorStage::SemanticValidate, opIndex1Based,
                                        UINT32_MAX, 0u, 0u, 1u);
            }
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, true)) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresTimeSubscribe:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u || cmd.keyB == 0u || cmd.u32A == 0u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresMaterialSetParam:
        case ScriptUnifiedOpCode::PresMaterialClearParam:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyB == 0u) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresTweenSequence:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u || cmd.keyB == 0u || !ValidateNonNegativeFinite(cmd.f2)) return badArg(2u);
            if (cmd.u32A <= static_cast<uint32_t>(ClockDomain::SimulationFixed) ||
                cmd.u32A > static_cast<uint32_t>(ClockDomain::InstanceLocal)) {
                return FirstError::Make(ContractError::InvalidState, ErrorStage::SemanticValidate, opIndex1Based,
                                        UINT32_MAX, 0u, 0u, 3u);
            }
            break;
        case ScriptUnifiedOpCode::PresTweenControl:
            // A control targets either this batch's typed local or a previously
            // published slot. A mixed identity must not silently pick a winner.
            if (cmd.keyA != 0u) {
                if (cmd.keyA >= UINT32_MAX || cmd.targetLocalRef != 0u) return badArg(1u);
            } else if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
                return badArg(1u);
            }
            if (cmd.u32A == 0u || cmd.u32B > 3u || !ValidateNonNegativeFinite(cmd.f3)) return badArg(2u);
            break;
        case ScriptUnifiedOpCode::PresGeometrySetPoints:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u || cmd.u32C == 0u || cmd.u32C > kScriptMaxGeometryPointsPerOp ||
                !ValidatePositiveFinite(cmd.f3)) {
                return badArg(2u);
            }
            break;
        case ScriptUnifiedOpCode::PresGeometryAttachEndpoints:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) return badArg(1u);
            if (cmd.keyA == 0u || !ValidateBatchLocalRef(cmd.secondaryLocalRef, createdLocalCount, false) ||
                !ValidateBatchLocalRef(cmd.auxLocalRef, createdLocalCount, false)) {
                return badArg(2u);
            }
            break;
        case ScriptUnifiedOpCode::PresDrawBegin:
            if (cmd.u32A == 0u) return badArg(1u);
            break;
        case ScriptUnifiedOpCode::PresDrawSector:
            if (!ValidatePositiveFinite(cmd.f2) || cmd.u32C == 0u || cmd.u32C > 256u ||
                cmd.valueBits > UINT32_MAX || !IsFiniteF32(BitsToF32(static_cast<uint32_t>(cmd.valueBits)))) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresDrawPolyline:
            if (!ValidatePositiveFinite(cmd.f3) || cmd.valueBits > UINT32_MAX ||
                !IsFiniteF32(BitsToF32(static_cast<uint32_t>(cmd.valueBits)))) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresDrawEnd:
            break;
        case ScriptUnifiedOpCode::PresMaskPush:
            if (cmd.u32A == 0u || !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) ||
                !ValidateNonNegativeFinite(cmd.f2)) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresMaskBind:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) || cmd.assetGuid == 0u) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresMaskPop:
            if (cmd.u32A == 0u) return badArg(1u);
            break;
        case ScriptUnifiedOpCode::PresQualityRequestTier:
            if (cmd.u32C > 3u) return badArg(1u);
            break;
        case ScriptUnifiedOpCode::PresCameraFollow:
            if (cmd.u32A == 0u || !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) ||
                !ValidateNonNegativeFinite(cmd.f0)) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresCameraShake:
            if (cmd.u32A == 0u || !ValidateNonNegativeFinite(cmd.f0) || !ValidateNonNegativeFinite(cmd.f1)) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresCameraParallax:
            if (cmd.u32A == 0u || cmd.u32C == 0u) return badArg(1u);
            break;
        case ScriptUnifiedOpCode::PresTargetCreate:
            if (cmd.u32A == 0u || cmd.u32B == 0u || cmd.u32A > 4096u || cmd.u32B > 4096u || cmd.keyA == 0u) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresTargetRoute:
            if (cmd.u32A == 0u || !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) ||
                !ValidateBatchLocalRef(cmd.secondaryLocalRef, createdLocalCount, false)) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresTargetReadAsync:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) || cmd.valueBits == 0u) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresUiBindImage:
        case ScriptUnifiedOpCode::PresUiBindVisual:
        case ScriptUnifiedOpCode::PresUiUnbind: {
            // Explicit leases must match an already mounted binding. A declared visual
            // is resolved in the committed window table after same-step window pushes.
            const bool unbind = cmd.opcode == ScriptUnifiedOpCode::PresUiUnbind;
            const bool declared = cmd.flags == 1u && cmd.opcode != ScriptUnifiedOpCode::PresUiBindImage;
            if (!cmd.keyA || !cmd.keyB || (declared ? cmd.u32B != 0u : (cmd.flags != 0u || !cmd.u32B)) ||
                (!unbind && !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false))) {
                return badArg(1u);
            }
            break;
        }
        case ScriptUnifiedOpCode::PresEffectDetach:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) || cmd.u32A == 0u) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresEffectStopEmission:
        case ScriptUnifiedOpCode::PresEffectRelease:
            if (cmd.u32A == 0u ||
                (cmd.keyA != 0u ? cmd.keyA >= UINT32_MAX || cmd.targetLocalRef != 0u
                                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false))) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresGeometryStopSampling:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) || cmd.keyA == 0u) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresTargetRelease:
            if (!ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false) || cmd.u32A == 0u) {
                return badArg(1u);
            }
            break;
        case ScriptUnifiedOpCode::PresScopeRetire:
            if (cmd.keyA == 0u || cmd.u32A == 0u) return badArg(1u);
            break;
        default:
            return badArg(0u);
    }
    return FirstError{};
}

// CORE-08: Script Spine ergonomics payloads (mix rule table, animation event VFX binding,
// and frame animation event readback; pure Foundation, zero STL).
struct ScriptSpineMixRuleCmd {
    ScriptEntityUuid actorUuid{};
    uint32_t targetLocalRef = 0u;
    uint32_t fromAnimKey = 0u; // Both 0 => set default mix duration; both non-zero => pairwise mix rule.
    uint32_t toAnimKey = 0u;
    float durationSec = 0.0f;
};
static_assert(std::is_trivially_copyable_v<ScriptSpineMixRuleCmd>);
static_assert(std::is_standard_layout_v<ScriptSpineMixRuleCmd>);

struct ScriptSpineEventVfxRuleCmd {
    ScriptEntityUuid actorUuid{};
    uint32_t targetLocalRef = 0u;
    uint32_t eventKey = 0u;
    uint64_t vfxAssetGuid = 0u;
    uint32_t socketKey = 0u; // 0 => actor root
    uint32_t burstCount = 1u;
    uint32_t tintRgba = 0xFFFFFFFFu;
    float scale = 1.0f;
};
static_assert(std::is_trivially_copyable_v<ScriptSpineEventVfxRuleCmd>);
static_assert(std::is_standard_layout_v<ScriptSpineEventVfxRuleCmd>);

struct ScriptSpineAnimEventSummary {
    ScriptEntityUuid actorUuid{};
    uint64_t advanceSeq = 0u;
    uint64_t playbackId = 0u;
    uint32_t trackIndex = 0u;
    uint32_t eventKey = 0u;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    float eventTimeSec = 0.0f;
};
static_assert(std::is_trivially_copyable_v<ScriptSpineAnimEventSummary>);
static_assert(std::is_standard_layout_v<ScriptSpineAnimEventSummary>);

[[nodiscard]] inline nova::presentation::contract::FirstError ValidateSpineMixRuleCmd(
    const ScriptSpineMixRuleCmd& cmd, uint32_t opIndex1Based, uint32_t createdLocalCount) noexcept {
    using namespace nova::presentation::contract;
    auto badArg = [&](uint64_t fieldId) noexcept {
        return FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, opIndex1Based,
                                UINT32_MAX, 0u, 0u, fieldId);
    };
    const bool hasUuid = cmd.actorUuid.IsValid();
    if (hasUuid ? (cmd.targetLocalRef != 0u)
                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
        return badArg(1u);
    }
    if ((cmd.fromAnimKey == 0u) != (cmd.toAnimKey == 0u)) {
        return badArg(2u);
    }
    if (!ValidateNonNegativeFinite(cmd.durationSec)) {
        return badArg(3u);
    }
    return FirstError{};
}

[[nodiscard]] inline nova::presentation::contract::FirstError ValidateSpineEventVfxRuleCmd(
    const ScriptSpineEventVfxRuleCmd& cmd, uint32_t opIndex1Based, uint32_t createdLocalCount) noexcept {
    using namespace nova::presentation::contract;
    auto badArg = [&](uint64_t fieldId) noexcept {
        return FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, opIndex1Based,
                                UINT32_MAX, 0u, cmd.vfxAssetGuid, fieldId);
    };
    const bool hasUuid = cmd.actorUuid.IsValid();
    if (hasUuid ? (cmd.targetLocalRef != 0u)
                : !ValidateBatchLocalRef(cmd.targetLocalRef, createdLocalCount, false)) {
        return badArg(1u);
    }
    if (cmd.eventKey == 0u || cmd.vfxAssetGuid == 0u || cmd.burstCount == 0u ||
        !ValidatePositiveFinite(cmd.scale)) {
        return badArg(2u);
    }
    return FirstError{};
}

// Per-step unified batch budget & first-error tracker shared by Interpreter and NanoAOT host.
// Enforces V17 exact caps (Scene 1024, UI 256, VFX 64, Total 2048) and first-error immutability.
struct ScriptBatchBudgetTracker {
    uint32_t totalOps = 0u;
    uint32_t sceneOps = 0u;
    uint32_t uiOps = 0u;
    uint32_t vfxOps = 0u;
    uint32_t presentationOps = 0u;
    uint32_t payloadBytes = 0u;
    uint32_t createdLocalRefs = 0u;
    nova::presentation::contract::FirstErrorLatch errorLatch{};

    constexpr void Reset() noexcept {
        totalOps = 0u;
        sceneOps = 0u;
        uiOps = 0u;
        vfxOps = 0u;
        presentationOps = 0u;
        payloadBytes = 0u;
        createdLocalRefs = 0u;
        errorLatch.Reset();
    }

    [[nodiscard]] constexpr bool TryAcceptOp(ScriptUnifiedOpCode op,
                                             uint32_t opPayloadBytes,
                                             nova::presentation::contract::ErrorStage stage,
                                             uint32_t* outLocalRef = nullptr) noexcept {
        using namespace nova::presentation::contract;
        if (outLocalRef != nullptr) {
            *outLocalRef = 0u;
        }
        if (errorLatch.HasError()) {
            return false;
        }
        const uint32_t nextOrdinal = totalOps + 1u;
        if (!IsValidUnifiedOpCode(static_cast<uint16_t>(op))) {
            errorLatch.TryLatch(FirstError::Make(ContractError::InvalidArgument, stage, nextOrdinal));
            return false;
        }
        if (totalOps >= kScriptMaxTotalOpsPerStep) {
            errorLatch.TryLatch(FirstError::Make(ContractError::OutOfCapacity, stage, nextOrdinal, UINT32_MAX, 0u, 0u,
                                                 static_cast<uint64_t>(op), kScriptMaxTotalOpsPerStep + 1u,
                                                 kScriptMaxTotalOpsPerStep));
            return false;
        }
        const ScriptOpBudgetDomain dom = GetUnifiedOpBudgetDomain(op);
        if (dom == ScriptOpBudgetDomain::Scene && sceneOps >= kScriptMaxSceneOpsPerStep) {
            errorLatch.TryLatch(FirstError::Make(ContractError::OutOfCapacity, stage, nextOrdinal, UINT32_MAX, 0u, 0u,
                                                 static_cast<uint64_t>(op), kScriptMaxSceneOpsPerStep + 1u,
                                                 kScriptMaxSceneOpsPerStep));
            return false;
        }
        if (dom == ScriptOpBudgetDomain::Ui && uiOps >= kScriptMaxUiOpsPerStep) {
            errorLatch.TryLatch(FirstError::Make(ContractError::OutOfCapacity, stage, nextOrdinal, UINT32_MAX, 0u, 0u,
                                                 static_cast<uint64_t>(op), kScriptMaxUiOpsPerStep + 1u,
                                                 kScriptMaxUiOpsPerStep));
            return false;
        }
        if (dom == ScriptOpBudgetDomain::Vfx && vfxOps >= kScriptMaxVfxOpsPerStep) {
            errorLatch.TryLatch(FirstError::Make(ContractError::OutOfCapacity, stage, nextOrdinal, UINT32_MAX, 0u, 0u,
                                                 static_cast<uint64_t>(op), kScriptMaxVfxOpsPerStep + 1u,
                                                 kScriptMaxVfxOpsPerStep));
            return false;
        }
        if (static_cast<uint16_t>(op) >= 16u && presentationOps >= kScriptMaxPresentationOpsPerStep) {
            errorLatch.TryLatch(FirstError::Make(ContractError::OutOfCapacity, stage, nextOrdinal, UINT32_MAX, 0u, 0u,
                                                 static_cast<uint64_t>(op), kScriptMaxPresentationOpsPerStep + 1u,
                                                 kScriptMaxPresentationOpsPerStep));
            return false;
        }
        if (opPayloadBytes > kScriptMaxBatchPayloadBytes ||
            payloadBytes > kScriptMaxBatchPayloadBytes - opPayloadBytes) {
            // Keep the 32-bit diagnostic from wrapping on an oversized request.
            const uint32_t required = opPayloadBytes > UINT32_MAX - payloadBytes
                                          ? UINT32_MAX
                                          : payloadBytes + opPayloadBytes;
            errorLatch.TryLatch(FirstError::Make(
                ContractError::OutOfCapacity, stage, nextOrdinal, UINT32_MAX, 0u, 0u, static_cast<uint64_t>(op),
                required, kScriptMaxBatchPayloadBytes));
            return false;
        }

        totalOps = nextOrdinal;
        if (dom == ScriptOpBudgetDomain::Scene) {
            ++sceneOps;
        } else if (dom == ScriptOpBudgetDomain::Ui) {
            ++uiOps;
        } else if (dom == ScriptOpBudgetDomain::Vfx) {
            ++vfxOps;
        }
        if (static_cast<uint16_t>(op) >= 16u) {
            ++presentationOps;
        }
        payloadBytes += opPayloadBytes;
        if (UnifiedOpCreatesLocalRef(op)) {
            ++createdLocalRefs;
            if (outLocalRef != nullptr) {
                *outLocalRef = createdLocalRefs;
            }
        }
        return true;
    }

    constexpr void LatchExternalError(const nova::presentation::contract::FirstError& err) noexcept {
        errorLatch.TryLatch(err);
    }
};

// ============================================================================
// Read-Only UI Component State Feedback (Zero-STL, Zero-RmlUi, Frozen-ABI Safe)
// ============================================================================

enum class ScriptUiConfirmOutcome : uint8_t {
    Pending = 0u,
    Confirmed = 1u,
    Canceled = 2u,
    DismissedByBack = 3u,
    DismissedByBackdrop = 4u,
    ClosedExternally = 5u,
};

struct ScriptUiConfirmResultFeedback {
    char windowId[64]{};
    uint64_t requestTag = 0u;
    ScriptUiConfirmOutcome outcome = ScriptUiConfirmOutcome::Pending;
    bool hasResult = false;
    bool guardBlockedPrematureConfirm = false;
    uint32_t blockedConfirmAttempts = 0u;
    uint32_t blockedRoutingAttempts = 0u;

    [[nodiscard]] StringView WindowId() const noexcept { return StringView(windowId); }
};

struct ScriptUiStateFeedback {
    char activeThemeId[64]{};
    uint64_t themeGeneration = 0u;
    uint32_t activeToastCount = 0u;
    uint32_t queuedToastCount = 0u;
    uint32_t activeVirtualListCount = 0u;
    bool hasPendingThemeSwitch = false;
    bool hasActiveConfirmDialog = false;
    bool activeConfirmArmed = false;
    ScriptUiConfirmResultFeedback lastConfirmResult{};

    [[nodiscard]] StringView ActiveThemeId() const noexcept { return StringView(activeThemeId); }
};

struct ScriptUiVirtualListRangeFeedback {
    char listId[64]{};
    uint32_t totalItemCount = 0u;
    uint32_t firstVisible = 0u;
    uint32_t visibleCount = 0u;
    uint32_t renderStart = 0u;
    uint32_t renderCount = 0u;
    uint32_t activeSlotCount = 0u;
    uint32_t poolCapacity = 0u;
    int32_t selectedItemIndex = -1;
    uint64_t selectedItemKey = 0u;
    float scrollOffsetPx = 0.0f;
    float maxScrollOffsetPx = 0.0f;
    uint32_t peakActiveSlots = 0u;
    uint64_t scrollUpdates = 0u;
    uint64_t revision = 0u;

    [[nodiscard]] StringView ListId() const noexcept { return StringView(listId); }
};

// ============================================================================
// Wave 10: Spatial 2D Gameplay Queries & Camera2D Feel Types
// (Pure Foundation ABI: zero STL, zero raw SceneWorld/EntityHandle pointers)
// ============================================================================

enum class ScriptSpatialBoundsMode : uint8_t {
    Auto = 0u,
    PositionOnly = 1u,
    EntityBounds = 2u,
};

struct ScriptSpatialQueryFilter {
    // Bitmask checked against MetaComponent::layerMask (default all bits). Zero matches nothing (fail-closed).
    uint32_t layerMask = 0xFFFFFFFFu;
    // Optional bitmask checked against MetaComponent::flags: when non-zero, requires (entityFlags & tagMask) != 0.
    uint32_t tagMask = 0u;
    // Optional exact MetaComponent::kind filter enabled when filterKind == true.
    uint32_t requiredKind = 0u;
    bool filterKind = false;
    // Optional exact MetaComponent::tag UTF-8 match when non-empty.
    StringView requiredTag{};
    // When true, skips entities whose MetaComponent::active is false.
    bool activeOnly = true;
    // Optional self/entity exclusion by UUID or ScriptEntityRef (zero/invalid = no exclusion).
    ScriptEntityUuid excludeUuid{};
    ScriptEntityRef excludeRef{};
    // How entity world geometry is evaluated.
    ScriptSpatialBoundsMode boundsMode = ScriptSpatialBoundsMode::Auto;
};
static_assert(std::is_trivially_copyable_v<ScriptSpatialQueryFilter>);

struct ScriptSpatialQueryResult {
    // Number of refs written into caller's output span (<= outRefs.Size()), sorted in canonical EntityUUID order.
    uint32_t written = 0u;
    // Total number of matching entities in the world (may exceed outRefs.Size()).
    uint32_t totalMatched = 0u;
    // True iff totalMatched > outRefs.Size().
    bool truncated = false;
};
static_assert(std::is_trivially_copyable_v<ScriptSpatialQueryResult>);

struct ScriptNearestEntityMatch {
    ScriptEntityRef ref{};
    ScriptEntityUuid uuid{};
    Vec2 worldPosition{};
    float distanceSquared = 0.0f;
};
static_assert(std::is_trivially_copyable_v<ScriptNearestEntityMatch>);

// Per-call cached result of the most recent nearest-entity query on a script world bridge.
// Explicitly separates hit/miss (bool hit) from full 128-bit EntityUUID (allowing high!=0, low==0),
// world identity (worldKey), step-start snapshot index (-1 when missed/absent), and squared distance.
// Always cleared before every query and at every ResetWorld/StepWorld entry to prevent stale carry-over.
struct ScriptNearestEntityQueryState {
    bool hit = false;
    uint64_t worldKey = 0u;
    ScriptEntityUuid uuid{};
    int32_t entityIndex = -1;
    float distanceSquared = 0.0f;

    constexpr void Reset() noexcept {
        hit = false;
        worldKey = 0u;
        uuid = ScriptEntityUuid{};
        entityIndex = -1;
        distanceSquared = 0.0f;
    }
};
static_assert(std::is_trivially_copyable_v<ScriptNearestEntityQueryState>);
static_assert(std::is_standard_layout_v<ScriptNearestEntityQueryState>);

enum class ScriptCameraTraumaCurve : uint8_t {
    Quadratic = 2u, // intensity = trauma^2 (default)
    Cubic = 3u,     // intensity = trauma^3
};

struct ScriptCameraShakeConfig {
    float maxOffsetX = 16.0f;          // >= 0
    float maxOffsetY = 16.0f;          // >= 0
    float maxRotationRadians = 0.05f;  // >= 0
    float traumaDecayPerSecond = 1.5f; // >= 0
    float frequencyHz = 18.0f;         // > 0
    bool reducedMotion = false;        // accessibility guardrail: zeroes visual shake when true
    ScriptCameraTraumaCurve traumaCurve = ScriptCameraTraumaCurve::Quadratic;
};
static_assert(std::is_trivially_copyable_v<ScriptCameraShakeConfig>);

struct ScriptCameraFollowDeadzoneConfig {
    bool enabled = true;               // true activates controller follow in fixed steps; false returns to direct pos
    float dampingTauSeconds = 0.2f;    // <= 0 -> immediate snap
    Vec2 deadzoneHalfSize{};           // >= 0
    float deadzoneSoftness = 0.0f;     // >= 0
    float lookaheadTime = 0.0f;        // >= 0
    float maxLookaheadDistance = 0.0f; // >= 0 (0 = unclamped)
    float lookaheadTauSeconds = 0.15f; // <= 0 -> immediate
    Vec2 deadzoneOffset{};             // offset of deadzone center relative to camera center
    bool hasTarget = false;            // when true, updates follow target position/velocity
    Vec2 targetWorldPos{};
    Vec2 targetVelocity{};
    ScriptEntityUuid targetEntityUuid{}; // when valid, tracks live entity world position & velocity each tick
    bool teleportImmediate = false;      // snaps follow history immediately with zero flight
};
static_assert(std::is_trivially_copyable_v<ScriptCameraFollowDeadzoneConfig>);

struct ScriptCameraSnapshot {
    bool valid = false;
    uint64_t cameraGeneration = 0u;
    uint64_t tickIndex = 0u;
    float interpolationAlpha = 1.0f;

    Vec2 fixedPosition{};
    float fixedRotation = 0.0f;
    float fixedZoom = 1.0f;

    Vec2 visualPosition{};
    float visualRotation = 0.0f;
    float visualZoom = 1.0f;

    Vec2 shakeOffset{};
    float shakeRotationRadians = 0.0f;
    float shakeTrauma = 0.0f;
    float shakeIntensity = 0.0f;

    bool clampToBounds = false;
    Rect2 worldBounds{};
    bool pixelSnap = false;
    float pixelsPerUnit = 0.0f;
    bool followEnabled = false;
    bool reducedMotion = false;
};
static_assert(std::is_trivially_copyable_v<ScriptCameraSnapshot>);

// ============================================================================
// Unified Script World Context (5 Core Primitive Groups)
// ============================================================================

class IScriptWorldContext {
public:
    virtual ~IScriptWorldContext() {
        if (m_gameplayProvider.onContextDestroy != nullptr) {
            m_gameplayProvider.onContextDestroy(m_gameplayProvider.destroyUserData);
        }
        if (m_uiFeedbackProvider.onContextDestroy != nullptr) {
            m_uiFeedbackProvider.onContextDestroy(m_uiFeedbackProvider.userData);
        }
    }

    // ------------------------------------------------------------------------
    // Group 1: Step, Input Actions, UI Action Events & Candidate RNG
    // Rejection: undeclared actionId -> NotFound; cross-step borrow -> InvalidState;
    //            out-of-range UI event index -> OutOfRange.
    // ------------------------------------------------------------------------
    [[nodiscard]] virtual ScriptStepInfo StepInfo() const noexcept = 0;
    [[nodiscard]] virtual Result<ScriptActionState> ReadAction(uint64_t actionId) noexcept = 0;
    [[nodiscard]] virtual uint32_t DeclaredActionCount() const noexcept { return 0u; }
    [[nodiscard]] virtual Result<ScriptActionState> ReadActionAt(uint32_t /*index*/) noexcept {
        return Result<ScriptActionState>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Script"), StringView("action index out of range"), 1u});
    }
    [[nodiscard]] virtual Result<bool> IsKeyHeld(uint32_t keyCode) noexcept = 0;
    [[nodiscard]] virtual uint32_t ActivePointerCount() const noexcept = 0;
    [[nodiscard]] virtual Result<ScriptPointerState> ReadPointer(uint32_t pointerIndex = 0u) noexcept = 0;
    [[nodiscard]] virtual uint32_t UiActionEventCount() const noexcept = 0;
    [[nodiscard]] virtual Result<ScriptUiActionEvent> ReadUiActionEvent(uint32_t index) noexcept = 0;
    [[nodiscard]] virtual Result<uint32_t> NextRandomU32() noexcept = 0;
    [[nodiscard]] virtual Result<float> NextRandomFloat01() noexcept = 0;
    [[nodiscard]] virtual uint64_t CurrentRngState() const noexcept = 0;
    [[nodiscard]] virtual uint64_t CurrentRngIncrement() const noexcept { return 1u; }

    // ------------------------------------------------------------------------
    // Group 2: Scene & Entities
    // Rejection: wrong worldKey / stale generation -> StaleLease; duplicate UUID -> AlreadyExists;
    //            missing entity/parent -> NotFound; cycle / invalid transform -> InvalidArgument;
    //            capacity exceeded -> OutOfCapacity.
    // Note: FindEntityByUuid returning NotFound for a valid non-zero UUID is a normal lookup miss
    //       and MUST NOT latch ErrorLatch() (only zero UUID or invalid borrow latches).
    // ------------------------------------------------------------------------
    [[nodiscard]] virtual uint32_t EntityCount() const noexcept = 0;
    [[nodiscard]] virtual uint32_t EntityCapacity() const noexcept = 0;
    [[nodiscard]] virtual Result<ScriptEntityRef> FindEntityByUuid(ScriptEntityUuid uuid) noexcept = 0;
    [[nodiscard]] virtual Result<ScriptEntitySnapshot> ReadEntity(ScriptEntityRef ref) noexcept = 0;
    [[nodiscard]] virtual Result<ScriptEntitySnapshot> ReadEntityAt(uint32_t index) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSpawnEntity(const ScriptSpawnEntityDesc& desc) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueDestroyEntity(ScriptEntityRef ref) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueDestroyEntityByUuid(ScriptEntityUuid uuid) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSetParent(ScriptEntityRef child, ScriptEntityRef parent) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSetParentByUuid(ScriptEntityUuid childUuid,
                                                            ScriptEntityUuid parentUuid) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSetLocalTransform(ScriptEntityRef ref, ScriptTransform2D local) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSetLocalTransformByUuid(ScriptEntityUuid uuid,
                                                                    ScriptTransform2D local) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSetEntityProps(ScriptEntityRef ref,
                                                           const ScriptEntityPropsPatch& props) noexcept = 0;
    [[nodiscard]] virtual Result<void> QueueSetEntityPropsByUuid(ScriptEntityUuid uuid,
                                                                 const ScriptEntityPropsPatch& props) noexcept = 0;

    // ------------------------------------------------------------------------
    // Group 3: Presentation & Feedback
    // Rejection: undeclared texture/material/VFX asset -> NotFound; NaN/Inf/non-positive zoom
    //            or negative cornerRadius -> InvalidArgument; queue overflow -> OutOfCapacity.
    // ------------------------------------------------------------------------
    [[nodiscard]] virtual Result<void> StageSpriteVisual(ScriptEntityRef ref,
                                                         const ScriptSpriteVisualDesc& visual) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageSpriteVisualByUuid(ScriptEntityUuid uuid,
                                                               const ScriptSpriteVisualDesc& visual) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageCameraRequest(const ScriptCameraRequest& request) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageVfxEvent(const ScriptVfxEventRequest& event) noexcept = 0;

    // ------------------------------------------------------------------------
    // Group 4: Persistent Fields & UI / Locale Requests
    // Rejection: TypeGUID/stableFieldId/tombstone/write-permission mismatch -> IncompatibleContent;
    //            field table full -> OutOfCapacity; invalid model/field/window/locale -> InvalidArgument/NotFound.
    // ------------------------------------------------------------------------
    [[nodiscard]] virtual uint64_t ScriptTypeGuid() const noexcept = 0;
    [[nodiscard]] virtual Result<int64_t> ReadFieldI64(uint64_t typeGuid, uint64_t stableFieldId,
                                                       int64_t fallbackValue = 0) noexcept = 0;
    [[nodiscard]] virtual Result<void> WriteFieldI64(uint64_t typeGuid, uint64_t stableFieldId,
                                                     int64_t value) noexcept = 0;
    [[nodiscard]] virtual Result<double> ReadFieldF64(uint64_t typeGuid, uint64_t stableFieldId,
                                                      double fallbackValue = 0.0) noexcept = 0;
    [[nodiscard]] virtual Result<void> WriteFieldF64(uint64_t typeGuid, uint64_t stableFieldId,
                                                     double value) noexcept = 0;
    [[nodiscard]] virtual Result<bool> ReadFieldBool(uint64_t typeGuid, uint64_t stableFieldId,
                                                     bool fallbackValue = false) noexcept = 0;
    [[nodiscard]] virtual Result<void> WriteFieldBool(uint64_t typeGuid, uint64_t stableFieldId,
                                                      bool value) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageUiBindInt32(StringView modelName, StringView fieldName,
                                                        int32_t value) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageUiBindFloat32(StringView modelName, StringView fieldName,
                                                          float value) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageUiBindBool(StringView modelName, StringView fieldName,
                                                       bool value) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageUiBindText(StringView modelName, StringView fieldName,
                                                       StringView utf8Text) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageUiWindowCommand(const ScriptUiWindowCommand& command) noexcept = 0;
    [[nodiscard]] virtual Result<void> StageLocaleSwitch(StringView localeTag) noexcept = 0;
    [[nodiscard]] virtual StringView ActiveLocaleTag() const noexcept = 0;
    [[nodiscard]] virtual StringView ResolveLocalizedText(StringView locKey) const noexcept = 0;

    // ------------------------------------------------------------------------
    // Group 5: Level & Lifecycle Requests + Transactional Error Latch
    // Rejection: unknown target -> NotFound; conflicting level/restart requests in same step
    //            -> InvalidState; lifecycle switch inside ResetCandidate -> InvalidState.
    // ------------------------------------------------------------------------
    [[nodiscard]] virtual Result<void> RequestLevelSwitch(uint32_t targetLevelId,
                                                          StringView targetSceneName) noexcept = 0;
    [[nodiscard]] virtual Result<void> RequestRestart() noexcept = 0;
    [[nodiscard]] virtual Result<void> RequestSetPaused(bool paused) noexcept = 0;
    [[nodiscard]] virtual bool HasPendingLifecycleRequest() const noexcept = 0;
    [[nodiscard]] virtual ScriptErrorLatch ErrorLatch() const noexcept = 0;
    virtual void LatchScriptFault(Error error) noexcept = 0;

    // ------------------------------------------------------------------------
    // Group 6 (P21): Unified Presentation Ops, Receipts, First-Error & Generation
    // Defaulted so existing pre-P21 adapters keep compiling while P23/tests override.
    // ------------------------------------------------------------------------
    [[nodiscard]] virtual Result<uint32_t> StagePresentationCommand(const ScriptPresentationCmd& /*cmd*/) noexcept {
        return Result<uint32_t>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Runtime2D.Script"),
                                               StringView("presentation commands not enabled on this world context"),
                                               50u});
    }
    // CORE-08: Backwards-compatible default Spine mix / event-VFX / animation event readback hooks.
    [[nodiscard]] virtual Result<void> StageSpineMixRule(const ScriptSpineMixRuleCmd& cmd) noexcept {
        if (m_spineScriptProvider.stageMixRule != nullptr) {
            return m_spineScriptProvider.stageMixRule(m_spineScriptProvider.userData, cmd);
        }
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Runtime2D.Script"),
                                           StringView("Spine mix rule staging not enabled on this world context"),
                                           59u});
    }
    [[nodiscard]] virtual Result<void> StageSpineEventVfxRule(const ScriptSpineEventVfxRuleCmd& cmd) noexcept {
        if (m_spineScriptProvider.stageEventVfxRule != nullptr) {
            return m_spineScriptProvider.stageEventVfxRule(m_spineScriptProvider.userData, cmd);
        }
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Runtime2D.Script"),
                                           StringView("Spine event VFX binding not enabled on this world context"),
                                           60u});
    }
    [[nodiscard]] virtual uint32_t SpineAnimationEventCount() const noexcept {
        if (m_spineScriptProvider.animEventCount != nullptr) {
            return m_spineScriptProvider.animEventCount(m_spineScriptProvider.userData);
        }
        return 0u;
    }
    [[nodiscard]] virtual bool ReadSpineAnimationEventAt(uint32_t index,
                                                         ScriptSpineAnimEventSummary& out) const noexcept {
        if (m_spineScriptProvider.readAnimEventAt != nullptr) {
            return m_spineScriptProvider.readAnimEventAt(m_spineScriptProvider.userData, index, out);
        }
        out = ScriptSpineAnimEventSummary{};
        return false;
    }
    // Snapshot summary of an active unacknowledged presentation receipt (used by NanoAOT host parity).
    struct PresentationReceiptSummary {
        uint64_t requestId = 0u;
        int32_t status = 0;
        uint32_t errorCode = 0u;
        uint64_t resultHandle = 0u;
        uint32_t playGeneration = 0u;
        uint32_t opOrdinal = 0u;
    };
    [[nodiscard]] virtual uint32_t ActivePresentationReceiptCount() const noexcept { return 0u; }
    [[nodiscard]] virtual bool ReadActivePresentationReceiptAt(uint32_t /*index*/,
                                                               PresentationReceiptSummary& /*out*/) const noexcept {
        return false;
    }
    [[nodiscard]] virtual Result<nova::presentation::contract::CommandReceipt> QueryPresentationReceipt(
        uint64_t /*requestId*/) const noexcept {
        return Result<nova::presentation::contract::CommandReceipt>::Failure(
            Error{ErrorCode::NotFound, StringView("Runtime2D.Script"), StringView("receipt not found"), 51u});
    }
    [[nodiscard]] virtual Result<void> AcknowledgePresentationReceipt(uint64_t /*requestId*/) noexcept {
        return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("Runtime2D.Script"),
                                           StringView("receipt not found"), 52u});
    }
    [[nodiscard]] virtual nova::presentation::contract::FirstError FirstErrorRecord() const noexcept {
        const ScriptErrorLatch l = ErrorLatch();
        if (!l.hasError) {
            return nova::presentation::contract::FirstError{};
        }
        return nova::presentation::contract::FirstError::Make(
            ErrorCodeToContractError(l.firstError.code),
            nova::presentation::contract::ErrorStage::FixedStepPreflight, l.opIndex);
    }
    virtual void LatchFirstError(const nova::presentation::contract::FirstError& err) noexcept {
        if (err.HasError()) {
            LatchScriptFault(Error{ContractErrorToErrorCode(err.code), StringView("Runtime2D.Script"),
                                   StringView("presentation command rejected"), err.opIndex});
        }
    }
    [[nodiscard]] virtual StringView PresentationProtocolDigest() const noexcept {
        return StringView(kScriptPresentationProtocolDigestSha256);
    }
    [[nodiscard]] virtual uint64_t ActiveProgramGeneration() const noexcept {
        return static_cast<uint64_t>(StepInfo().scriptVersion);
    }
    [[nodiscard]] virtual Result<void> ValidateTicketGeneration(
        const nova::presentation::contract::AsyncTicket& ticket) const noexcept {
        using namespace nova::presentation::contract;
        if (!ticket.IsValid()) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("Runtime2D.Script"), StringView("invalid async ticket"), 53u});
        }
        const ScriptStepInfo info = StepInfo();
        if (ticket.world.raw != info.worldKey) {
            return Result<void>::Failure(Error{ErrorCode::CrossContext, StringView("Runtime2D.Script"),
                                               StringView("async ticket worldKey mismatch"), 53u});
        }
        if (static_cast<uint64_t>(ticket.programVersion) != ActiveProgramGeneration()) {
            return Result<void>::Failure(Error{ErrorCode::VersionMismatch, StringView("Runtime2D.Script"),
                                               StringView("async ticket invalidated by hot reload"), 53u});
        }
        return Result<void>::Success();
    }

    // ------------------------------------------------------------------------
    // Read-Only UI Component State Feedback (Non-virtual: preserves vtable & frozen ABI)
    // ------------------------------------------------------------------------
    [[nodiscard]] ScriptUiStateFeedback QueryUiStateFeedback() const noexcept {
        ScriptUiStateFeedback out{};
        if (m_uiFeedbackProvider.queryUiState != nullptr) {
            m_uiFeedbackProvider.queryUiState(m_uiFeedbackProvider.userData, m_uiFeedbackProvider.worldKey,
                                              m_uiFeedbackProvider.isResetCandidate, out);
        }
        return out;
    }
    [[nodiscard]] uint32_t ActiveUiToastCount() const noexcept {
        return QueryUiStateFeedback().activeToastCount;
    }
    [[nodiscard]] ScriptUiConfirmResultFeedback LastUiConfirmResult() const noexcept {
        return QueryUiStateFeedback().lastConfirmResult;
    }
    [[nodiscard]] Result<ScriptUiVirtualListRangeFeedback> QueryUiVirtualListRange(
        StringView listId) const noexcept {
        if (listId.IsEmpty() || listId.Size() >= 64u) {
            return Result<ScriptUiVirtualListRangeFeedback>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Runtime2D.Script"),
                      StringView("invalid virtual list id"), 54u});
        }
        ScriptUiVirtualListRangeFeedback out{};
        if (m_uiFeedbackProvider.queryVirtualListRange != nullptr &&
            m_uiFeedbackProvider.queryVirtualListRange(m_uiFeedbackProvider.userData, m_uiFeedbackProvider.worldKey,
                                                       m_uiFeedbackProvider.isResetCandidate, listId, out)) {
            return Result<ScriptUiVirtualListRangeFeedback>::Success(out);
        }
        return Result<ScriptUiVirtualListRangeFeedback>::Failure(
            Error{ErrorCode::NotFound, StringView("Runtime2D.Script"),
                  StringView("virtual list not found"), 54u});
    }

    // ------------------------------------------------------------------------
    // Wave 10: Spatial 2D Gameplay Queries & Camera2D Gameplay Feel Controls
    // (Non-virtual: preserves frozen vtable & ABI; zero-STL; fail-closed)
    // ------------------------------------------------------------------------
    [[nodiscard]] Result<ScriptSpatialQueryResult> QueryEntitiesInRect(
        const Rect2& rect, Span<ScriptEntityRef> outRefs,
        const ScriptSpatialQueryFilter& filter = {}) const noexcept {
        if (m_gameplayProvider.queryEntitiesInRect == nullptr) {
            return Result<ScriptSpatialQueryResult>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("spatial query unavailable outside active bound step"), 55u});
        }
        return m_gameplayProvider.queryEntitiesInRect(m_gameplayProvider.userData, rect, outRefs, filter);
    }
    [[nodiscard]] Result<ScriptSpatialQueryResult> QueryEntitiesInRadius(
        Vec2 center, float radius, Span<ScriptEntityRef> outRefs,
        const ScriptSpatialQueryFilter& filter = {}) const noexcept {
        if (m_gameplayProvider.queryEntitiesInRadius == nullptr) {
            return Result<ScriptSpatialQueryResult>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("spatial query unavailable outside active bound step"), 55u});
        }
        return m_gameplayProvider.queryEntitiesInRadius(m_gameplayProvider.userData, center, radius, outRefs, filter);
    }
    [[nodiscard]] Result<Optional<ScriptNearestEntityMatch>> FindNearestEntity(
        Vec2 origin, const ScriptSpatialQueryFilter& filter = {}) const noexcept {
        if (m_gameplayProvider.findNearestEntity == nullptr) {
            return Result<Optional<ScriptNearestEntityMatch>>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("spatial query unavailable outside active bound step"), 55u});
        }
        return m_gameplayProvider.findNearestEntity(m_gameplayProvider.userData, origin, false, 0.0f, filter);
    }
    [[nodiscard]] Result<Optional<ScriptNearestEntityMatch>> FindNearestEntity(
        Vec2 origin, float maxRadius, const ScriptSpatialQueryFilter& filter = {}) const noexcept {
        if (m_gameplayProvider.findNearestEntity == nullptr) {
            return Result<Optional<ScriptNearestEntityMatch>>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("spatial query unavailable outside active bound step"), 55u});
        }
        return m_gameplayProvider.findNearestEntity(m_gameplayProvider.userData, origin, true, maxRadius, filter);
    }

    [[nodiscard]] Result<void> AddCameraTrauma(float traumaDelta, uint32_t seed = 0u) noexcept {
        if (m_gameplayProvider.addCameraTrauma == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("camera feel control unavailable outside active bound step"), 56u});
        }
        return m_gameplayProvider.addCameraTrauma(m_gameplayProvider.userData, traumaDelta, seed);
    }
    [[nodiscard]] Result<void> ConfigureCameraShake(const ScriptCameraShakeConfig& config) noexcept {
        if (m_gameplayProvider.configureCameraShake == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("camera feel control unavailable outside active bound step"), 56u});
        }
        return m_gameplayProvider.configureCameraShake(m_gameplayProvider.userData, config);
    }
    [[nodiscard]] Result<void> ConfigureCameraFollowDeadzone(
        const ScriptCameraFollowDeadzoneConfig& config) noexcept {
        if (m_gameplayProvider.configureCameraFollowDeadzone == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("camera feel control unavailable outside active bound step"), 56u});
        }
        return m_gameplayProvider.configureCameraFollowDeadzone(m_gameplayProvider.userData, config);
    }
    [[nodiscard]] Result<void> SetCameraWorldBounds(const Rect2& worldBounds, bool enabled = true) noexcept {
        if (m_gameplayProvider.setCameraWorldBounds == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("camera feel control unavailable outside active bound step"), 56u});
        }
        return m_gameplayProvider.setCameraWorldBounds(m_gameplayProvider.userData, worldBounds, enabled);
    }
    [[nodiscard]] Result<void> SetCameraPixelSnap(bool enabled, float pixelsPerUnit = 0.0f) noexcept {
        if (m_gameplayProvider.setCameraPixelSnap == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("camera feel control unavailable outside active bound step"), 56u});
        }
        return m_gameplayProvider.setCameraPixelSnap(m_gameplayProvider.userData, enabled, pixelsPerUnit);
    }
    [[nodiscard]] Result<void> ResetCameraShake(uint32_t seed = 1u) noexcept {
        if (m_gameplayProvider.resetCameraShake == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("camera feel control unavailable outside active bound step"), 56u});
        }
        return m_gameplayProvider.resetCameraShake(m_gameplayProvider.userData, seed);
    }
    [[nodiscard]] ScriptCameraSnapshot QueryCameraSnapshot() const noexcept {
        ScriptCameraSnapshot out{};
        if (m_gameplayProvider.queryCameraSnapshot != nullptr) {
            m_gameplayProvider.queryCameraSnapshot(m_gameplayProvider.userData, out);
        }
        return out;
    }

    // ------------------------------------------------------------------------
    // Wave 12: Hitstop, Time-Scale, Haptics & Input Buffer/Combo Helpers
    // (Non-virtual: preserves frozen vtable & ABI; zero-STL; fail-closed)
    // ------------------------------------------------------------------------
    static constexpr float kMinTimeScale = 0.0f;
    static constexpr float kMaxTimeScale = 4.0f;
    static constexpr float kMaxHitstopSec = 4.0f;
    static constexpr uint32_t kMaxGamepadSlots = 4u;
    static constexpr uint32_t kMaxHapticsDurationMs = 5000u;

    [[nodiscard]] Result<void> TriggerHitstop(float durationSec) noexcept {
        if (isfinite(durationSec) == 0 || durationSec < 0.0f || durationSec > kMaxHitstopSec) {
            const Error err{ErrorCode::InvalidArgument, StringView("Runtime2D.Script"),
                            StringView("hitstop duration must be finite in [0, 4]"), 57u};
            LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        if (m_feelInputProvider.triggerHitstop == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("hitstop control unavailable outside active bound step"), 57u});
        }
        const float cleanSec = durationSec == 0.0f ? 0.0f : durationSec;
        return m_feelInputProvider.triggerHitstop(m_feelInputProvider.userData, cleanSec);
    }

    [[nodiscard]] Result<void> SetTimeScale(float scale) noexcept {
        if (isfinite(scale) == 0 || scale < kMinTimeScale || scale > kMaxTimeScale) {
            const Error err{ErrorCode::InvalidArgument, StringView("Runtime2D.Script"),
                            StringView("time scale must be finite in [0, 4]"), 57u};
            LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        if (m_feelInputProvider.setTimeScale == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("time scale control unavailable outside active bound step"), 57u});
        }
        const float cleanScale = scale == 0.0f ? 0.0f : scale;
        return m_feelInputProvider.setTimeScale(m_feelInputProvider.userData, cleanScale);
    }

    [[nodiscard]] Result<void> TriggerHapticsPulse(uint32_t padIndex, float lowFreq, float highFreq,
                                                   uint32_t durationMs) noexcept {
        if (padIndex >= kMaxGamepadSlots || isfinite(lowFreq) == 0 || isfinite(highFreq) == 0 ||
            lowFreq < 0.0f || highFreq < 0.0f) {
            const Error err{ErrorCode::InvalidArgument, StringView("Runtime2D.Script"),
                            StringView("haptics pulse requires padIndex < 4 and finite non-negative motors"), 58u};
            LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        if (m_feelInputProvider.triggerHapticsPulse == nullptr) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Runtime2D.Script"),
                      StringView("haptics control unavailable outside active bound step"), 58u});
        }
        const float clampedLow = lowFreq == 0.0f ? 0.0f : (lowFreq > 1.0f ? 1.0f : lowFreq);
        const float clampedHigh = highFreq == 0.0f ? 0.0f : (highFreq > 1.0f ? 1.0f : highFreq);
        const uint32_t clampedDur = durationMs > kMaxHapticsDurationMs ? kMaxHapticsDurationMs : durationMs;
        return m_feelInputProvider.triggerHapticsPulse(m_feelInputProvider.userData, padIndex, clampedLow, clampedHigh,
                                                       clampedDur);
    }

    [[nodiscard]] bool ConsumeBufferedAction(uint64_t actionId) noexcept {
        if (actionId == 0u || m_feelInputProvider.consumeBufferedAction == nullptr) {
            return false;
        }
        return m_feelInputProvider.consumeBufferedAction(m_feelInputProvider.userData, actionId);
    }

    [[nodiscard]] bool HasComboMatch(uint64_t comboId) const noexcept {
        if (comboId == 0u || m_feelInputProvider.hasComboMatch == nullptr) {
            return false;
        }
        return m_feelInputProvider.hasComboMatch(m_feelInputProvider.userData, comboId);
    }

    [[nodiscard]] uint32_t BufferedActionCount() const noexcept {
        if (m_feelInputProvider.bufferedActionCount == nullptr) {
            return 0u;
        }
        return m_feelInputProvider.bufferedActionCount(m_feelInputProvider.userData);
    }

    [[nodiscard]] uint64_t BufferedActionIdAt(uint32_t index) const noexcept {
        if (m_feelInputProvider.bufferedActionIdAt == nullptr) {
            return 0u;
        }
        return m_feelInputProvider.bufferedActionIdAt(m_feelInputProvider.userData, index);
    }

    [[nodiscard]] uint32_t ActiveComboMatchCount() const noexcept {
        if (m_feelInputProvider.activeComboMatchCount == nullptr) {
            return 0u;
        }
        return m_feelInputProvider.activeComboMatchCount(m_feelInputProvider.userData);
    }

    [[nodiscard]] uint64_t ActiveComboMatchIdAt(uint32_t index) const noexcept {
        if (m_feelInputProvider.activeComboMatchIdAt == nullptr) {
            return 0u;
        }
        return m_feelInputProvider.activeComboMatchIdAt(m_feelInputProvider.userData, index);
    }

protected:
    friend bool ReadScriptUiVirtualListAt(const IScriptWorldContext& ctx, uint32_t index,
                                          ScriptUiVirtualListRangeFeedback& outRange) noexcept;

    struct UiFeedbackProvider {
        void* userData = nullptr;
        uint64_t worldKey = 0u;
        bool isResetCandidate = false;
        void (*queryUiState)(void* userData, uint64_t worldKey, bool isResetCandidate,
                             ScriptUiStateFeedback& outState) noexcept = nullptr;
        bool (*queryVirtualListRange)(void* userData, uint64_t worldKey, bool isResetCandidate, StringView listId,
                                      ScriptUiVirtualListRangeFeedback& outRange) noexcept = nullptr;
        void (*onContextDestroy)(void* userData) noexcept = nullptr;
        bool (*readVirtualListAt)(void* userData, uint64_t worldKey, bool isResetCandidate, uint32_t index,
                                  ScriptUiVirtualListRangeFeedback& outRange) noexcept = nullptr;
    };

    struct SpineScriptProvider {
        void* userData = nullptr;
        Result<void> (*stageMixRule)(void* userData, const ScriptSpineMixRuleCmd& cmd) noexcept = nullptr;
        Result<void> (*stageEventVfxRule)(void* userData, const ScriptSpineEventVfxRuleCmd& cmd) noexcept = nullptr;
        uint32_t (*animEventCount)(void* userData) noexcept = nullptr;
        bool (*readAnimEventAt)(void* userData, uint32_t index, ScriptSpineAnimEventSummary& out) noexcept = nullptr;
    };

    struct GameplayProvider {
        void* userData = nullptr;
        void* destroyUserData = nullptr;
        Result<ScriptSpatialQueryResult> (*queryEntitiesInRect)(
            void* userData, const Rect2& rect, Span<ScriptEntityRef> outRefs,
            const ScriptSpatialQueryFilter& filter) noexcept = nullptr;
        Result<ScriptSpatialQueryResult> (*queryEntitiesInRadius)(
            void* userData, Vec2 center, float radius, Span<ScriptEntityRef> outRefs,
            const ScriptSpatialQueryFilter& filter) noexcept = nullptr;
        Result<Optional<ScriptNearestEntityMatch>> (*findNearestEntity)(
            void* userData, Vec2 origin, bool hasMaxRadius, float maxRadius,
            const ScriptSpatialQueryFilter& filter) noexcept = nullptr;
        Result<void> (*addCameraTrauma)(void* userData, float traumaDelta, uint32_t seed) noexcept = nullptr;
        Result<void> (*configureCameraShake)(void* userData, const ScriptCameraShakeConfig& config) noexcept = nullptr;
        Result<void> (*configureCameraFollowDeadzone)(
            void* userData, const ScriptCameraFollowDeadzoneConfig& config) noexcept = nullptr;
        Result<void> (*setCameraWorldBounds)(void* userData, const Rect2& worldBounds, bool enabled) noexcept = nullptr;
        Result<void> (*setCameraPixelSnap)(void* userData, bool enabled, float pixelsPerUnit) noexcept = nullptr;
        Result<void> (*resetCameraShake)(void* userData, uint32_t seed) noexcept = nullptr;
        void (*queryCameraSnapshot)(void* userData, ScriptCameraSnapshot& outSnap) noexcept = nullptr;
        void (*onContextDestroy)(void* destroyUserData) noexcept = nullptr;
    };

    struct FeelInputProvider {
        void* userData = nullptr;
        Result<void> (*triggerHitstop)(void* userData, float durationSec) noexcept = nullptr;
        Result<void> (*setTimeScale)(void* userData, float scale) noexcept = nullptr;
        Result<void> (*triggerHapticsPulse)(void* userData, uint32_t padIndex, float lowFreq, float highFreq,
                                            uint32_t durationMs) noexcept = nullptr;
        bool (*consumeBufferedAction)(void* userData, uint64_t actionId) noexcept = nullptr;
        bool (*hasComboMatch)(void* userData, uint64_t comboId) noexcept = nullptr;
        uint32_t (*bufferedActionCount)(void* userData) noexcept = nullptr;
        uint64_t (*bufferedActionIdAt)(void* userData, uint32_t index) noexcept = nullptr;
        uint32_t (*activeComboMatchCount)(void* userData) noexcept = nullptr;
        uint64_t (*activeComboMatchIdAt)(void* userData, uint32_t index) noexcept = nullptr;
    };

    void SetUiFeedbackProvider(UiFeedbackProvider provider) noexcept {
        m_uiFeedbackProvider = provider;
    }

    void ClearUiFeedbackQueries() noexcept {
        m_uiFeedbackProvider.worldKey = 0u;
        m_uiFeedbackProvider.isResetCandidate = false;
        m_uiFeedbackProvider.queryUiState = nullptr;
        m_uiFeedbackProvider.queryVirtualListRange = nullptr;
        m_uiFeedbackProvider.readVirtualListAt = nullptr;
    }

    void SetSpineScriptProvider(SpineScriptProvider provider) noexcept {
        m_spineScriptProvider = provider;
    }

    void ClearSpineScriptProvider() noexcept {
        m_spineScriptProvider = SpineScriptProvider{};
    }

    void SetGameplayProvider(GameplayProvider provider) noexcept {
        m_gameplayProvider = provider;
    }

    void ClearGameplayQueries() noexcept {
        m_gameplayProvider.userData = nullptr;
        m_gameplayProvider.queryEntitiesInRect = nullptr;
        m_gameplayProvider.queryEntitiesInRadius = nullptr;
        m_gameplayProvider.findNearestEntity = nullptr;
        m_gameplayProvider.addCameraTrauma = nullptr;
        m_gameplayProvider.configureCameraShake = nullptr;
        m_gameplayProvider.configureCameraFollowDeadzone = nullptr;
        m_gameplayProvider.setCameraWorldBounds = nullptr;
        m_gameplayProvider.setCameraPixelSnap = nullptr;
        m_gameplayProvider.resetCameraShake = nullptr;
        m_gameplayProvider.queryCameraSnapshot = nullptr;
    }

    void SetFeelInputProvider(FeelInputProvider provider) noexcept {
        m_feelInputProvider = provider;
    }

    void ClearFeelInputProvider() noexcept {
        m_feelInputProvider = FeelInputProvider{};
    }

private:
    UiFeedbackProvider m_uiFeedbackProvider{};
    GameplayProvider m_gameplayProvider{};
    FeelInputProvider m_feelInputProvider{};
    SpineScriptProvider m_spineScriptProvider{};
};

[[nodiscard]] inline bool ReadScriptUiVirtualListAt(const IScriptWorldContext& ctx, uint32_t index,
                                                    ScriptUiVirtualListRangeFeedback& outRange) noexcept {
    outRange = ScriptUiVirtualListRangeFeedback{};
    if (ctx.m_uiFeedbackProvider.readVirtualListAt == nullptr) {
        return false;
    }
    return ctx.m_uiFeedbackProvider.readVirtualListAt(ctx.m_uiFeedbackProvider.userData,
                                                      ctx.m_uiFeedbackProvider.worldKey,
                                                      ctx.m_uiFeedbackProvider.isResetCandidate, index, outRange);
}

// Host-side read-only UI component & Camera2D state feedback queries (zero-STL, zero-RmlUi public boundary).
class Runtime2DApp;

[[nodiscard]] ScriptUiStateFeedback QueryScriptUiStateFeedback(const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<ScriptUiVirtualListRangeFeedback> QueryScriptUiVirtualListRange(
    const Runtime2DApp& app, StringView listId) noexcept;
[[nodiscard]] ScriptCameraSnapshot QueryScriptCameraSnapshot(const Runtime2DApp& app) noexcept;

} // namespace nova::runtime2d
