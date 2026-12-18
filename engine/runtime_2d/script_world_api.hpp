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

#include <stddef.h>
#include <stdint.h>

#include <foundation.hpp>

#include "runtime2d_types.hpp"

namespace nova::runtime2d {

inline constexpr uint32_t kScriptWorldApiVersion = 1u;
inline constexpr uint32_t kScriptMaxUiActionNameBytes = 64u;
inline constexpr uint32_t kScriptMaxUiActionArgBytes = 128u;
inline constexpr uint32_t kScriptMaxSceneNameBytes = 48u;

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
// Unified Script World Context (5 Core Primitive Groups)
// ============================================================================

class IScriptWorldContext {
public:
    virtual ~IScriptWorldContext() = default;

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
};

} // namespace nova::runtime2d
