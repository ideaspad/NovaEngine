#pragma once

// P01 Presentation Common Protocol - Unified Command Operation Table, Batch Limits,
// Canonical Wire Encoding/Decoding & Preflight Validator.
//
// Freezes RFC-0016 §4 and docs/architecture/presentation/script-bridge.md §2-§6.
// Shared single source of truth for P01, P05, P21 (interpreter + NanoAOT), and P23.
// Zero STL containers/strings/algorithms (ADR-0012).

#include "catalog.hpp"

namespace nova::presentation::contract {

// ============================================================================
// Frozen Batch & Queue Limits (script-bridge.md §2, capacities_and_budgets.json)
// ============================================================================

inline constexpr uint32_t kMaxSceneOpsPerStep = 1024u;
inline constexpr uint32_t kMaxUiOpsPerStep = 256u;
inline constexpr uint32_t kMaxVfxOpsPerStep = 64u;
inline constexpr uint32_t kMaxTotalOpsPerBatch = 2048u;
inline constexpr uint32_t kMaxInboundUiActionsPerStep = 32u;
inline constexpr uint32_t kMaxScriptPersistentFields = 16u;
inline constexpr uint32_t kMaxConfirmQueueSteps = 4u;
inline constexpr uint32_t kDefaultConfirmQueueEvents = kMaxVfxOpsPerStep * kMaxConfirmQueueSteps; // 256
inline constexpr uint32_t kDefaultCorrectionWindowTicks = 64u;
inline constexpr uint32_t kMaxBatchPayloadBytes = 256u * 1024u; // 256 KiB

static_assert(kMaxSceneOpsPerStep == 1024u);
static_assert(kMaxUiOpsPerStep == 256u);
static_assert(kMaxVfxOpsPerStep == 64u);
static_assert(kMaxTotalOpsPerBatch == 2048u);
static_assert(kDefaultConfirmQueueEvents == 256u);

inline constexpr uint32_t kMagicCommandBatch = MakeFourCC('N', 'C', 'M', 'D');
inline constexpr uint16_t kCommandProtocolMajor = 1u;
inline constexpr uint16_t kCommandProtocolMinor = 0u;

// ============================================================================
// Command Families, Quota Buckets & Unified Operation Table
// ============================================================================

enum class QuotaBucket : uint8_t {
    None = 0u,  // Counts toward kMaxTotalOpsPerBatch only (e.g. ScriptField, Camera, Lifecycle)
    Scene = 1u, // Counts toward kMaxSceneOpsPerStep (1024) + total (2048)
    Ui = 2u,    // Counts toward kMaxUiOpsPerStep (256) + total (2048)
    Vfx = 3u,   // Counts toward kMaxVfxOpsPerStep (64) + total (2048)
};

// Domain permission bitmask for commands.
inline constexpr uint8_t kDomainMaskFixedStep = 0x01u;
inline constexpr uint8_t kDomainMaskPresentationVisual = 0x02u;
inline constexpr uint8_t kDomainMaskUiIndependent = 0x04u;
inline constexpr uint8_t kDomainMaskAll = kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent;

enum class CommandFamily : uint16_t {
    Invalid = 0u,
    SceneEntity = 1u,       // Scene entity spawn/destroy/parent/transform/props
    UiSystem = 2u,          // UI model bind / window stack / locale
    VfxEffect = 3u,         // Topic 01: Effect & particles
    Material = 4u,          // Topic 02: Material & Shader param overrides
    Tween = 5u,             // Topic 03: Property tweens
    Component = 6u,         // Topic 04: Multi-component slots & activation
    Sprite = 7u,            // Topic 05: Sprite & Atlas bindings / instanced submit
    Sorting = 8u,           // Topic 06: SortingGroup / order / slot interleaving
    Geometry = 9u,          // Topic 07: Shared Trail/Ribbon/Line dynamic meshes
    Mask = 10u,             // Topic 08: Sprite Mask / rect / stencil / soft mask
    Prefab = 11u,           // Topic 09: PrefabTree prewarm / instantiate / patch / retire
    Camera = 12u,           // Topic 10: Camera follow / shake / parallax / projection
    TimeEvent = 13u,        // Topic 11: Local clock rate / pause / restart / subscribe
    Quality = 14u,          // Topic 12: Quality tier request
    RenderTarget = 15u,     // Topic 13: RenderTexture create / route / readAsync / release
    DynamicDraw = 16u,      // Topic 14: Runtime 2D dynamic drawing
    Spine = 17u,            // Topic 15: Official Spine tracks / skins / sockets / slots
    RmlUiPresentation = 18u,// Topic 16: RmlUi image/visual binding
    ScriptField = 19u,      // Persistent script fields (outside Scene/UI/VFX sub-buckets)
    Lifecycle = 20u,        // Level switch / restart / pause / scope retire
};

// Unified P01/P21 operation code table (RFC-0016 §4 & script-bridge.md §3).
// Non-zero explicit values; unknown opcodes are strictly rejected.
enum class CommandOpCode : uint16_t {
    Invalid = 0u,

    // SceneEntity (0x01xx)
    SceneSpawnEntity = 0x0101u,
    SceneDestroyEntity = 0x0102u,
    SceneSetParent = 0x0103u,
    SceneSetLocalTransform = 0x0104u,
    SceneSetEntityProps = 0x0105u,
    SceneSetActive = 0x0106u,
    SceneSetVisible = 0x0107u,

    // UiSystem (0x02xx)
    UiBindInt32 = 0x0201u,
    UiBindFloat32 = 0x0202u,
    UiBindBool = 0x0203u,
    UiBindText = 0x0204u,
    UiWindowCommand = 0x0205u,
    UiLocaleSwitch = 0x0206u,

    // VfxEffect - Topic 01 (0x03xx)
    VfxPlay = 0x0301u,
    VfxBurst = 0x0302u,
    VfxDetach = 0x0303u,
    VfxStopEmission = 0x0304u,
    VfxRelease = 0x0305u,

    // Material - Topic 02 (0x04xx)
    MaterialSetParam = 0x0401u,
    MaterialClearParam = 0x0402u,
    MaterialSetBatch = 0x0403u,

    // Tween - Topic 03 (0x05xx)
    TweenSequence = 0x0501u,
    TweenPause = 0x0502u,
    TweenSeek = 0x0503u,
    TweenStop = 0x0504u,
    TweenComplete = 0x0505u,

    // Component - Topic 04 (0x06xx)
    ComponentAdd = 0x0601u,
    ComponentRemove = 0x0602u,
    ComponentSetEnabled = 0x0603u,
    ComponentSetFields = 0x0604u,

    // Sprite - Topic 05 (0x07xx)
    SpriteBind = 0x0701u,
    SpriteSetStyle = 0x0702u,
    SpriteFlip = 0x0703u,
    SpriteSubmitBatch = 0x0704u,

    // Sorting - Topic 06 (0x08xx)
    SortingSetGroup = 0x0801u,
    SortingSetOrder = 0x0802u,
    SortingInsertAtSlot = 0x0803u,

    // Geometry - Topic 07 (0x09xx)
    GeometrySetPoints = 0x0901u,
    GeometryAttachEndpoints = 0x0902u,
    GeometryStopSampling = 0x0903u,

    // Mask - Topic 08 (0x0Axx)
    MaskPush = 0x0A01u,
    MaskBind = 0x0A02u,
    MaskPop = 0x0A03u,

    // Prefab - Topic 09 (0x0Bxx)
    PrefabPrewarm = 0x0B01u,
    PrefabInstantiate = 0x0B02u,
    PrefabPatch = 0x0B03u,
    PrefabRetire = 0x0B04u,

    // Camera - Topic 10 (0x0Cxx)
    CameraSetRequest = 0x0C01u,
    CameraFollow = 0x0C02u,
    CameraShake = 0x0C03u,
    CameraParallax = 0x0C04u,

    // TimeEvent - Topic 11 (0x0Dxx)
    TimeSetRate = 0x0D01u,
    TimePause = 0x0D02u,
    TimeRestart = 0x0D03u,
    TimeSubscribe = 0x0D04u,

    // Quality - Topic 12 (0x0Exx)
    QualityRequestTier = 0x0E01u,

    // RenderTarget - Topic 13 (0x0Fxx)
    RenderTargetCreate = 0x0F01u,
    RenderTargetRoute = 0x0F02u,
    RenderTargetReadAsync = 0x0F03u,
    RenderTargetRelease = 0x0F04u,

    // DynamicDraw - Topic 14 (0x10xx)
    DynamicDrawBegin = 0x1001u,
    DynamicDrawSector = 0x1002u,
    DynamicDrawPolyline = 0x1003u,
    DynamicDrawEnd = 0x1004u,

    // Spine - Topic 15 (0x11xx)
    SpinePlayTrack = 0x1101u,
    SpineSetSkin = 0x1102u,
    SpineBindSocket = 0x1103u,
    SpineSplitSlot = 0x1104u,

    // RmlUiPresentation - Topic 16 (0x12xx)
    RmlUiBindImage = 0x1201u,
    RmlUiBindVisual = 0x1202u,
    RmlUiUnbind = 0x1203u,

    // ScriptField (0x13xx)
    ScriptWriteFieldI64 = 0x1301u,
    ScriptWriteFieldF64 = 0x1302u,
    ScriptWriteFieldBool = 0x1303u,

    // Lifecycle (0x14xx)
    LifecycleLoadLevel = 0x1401u,
    LifecycleRestart = 0x1402u,
    LifecycleSetPaused = 0x1403u,
    LifecycleRetireScope = 0x1404u,
};

struct CommandOpDescriptor {
    CommandOpCode opCode = CommandOpCode::Invalid;
    CommandFamily family = CommandFamily::Invalid;
    QuotaBucket quota = QuotaBucket::None;
    uint8_t allowedDomainMask = 0u;
    uint8_t createsLocalRef = 0u; // 1 if this op produces a batch-local target reference
    uint8_t requiresAssetGuid = 0u;
    uint16_t paramLayoutId = 0u;
    uint16_t minParamBytes = 0u;
};

static_assert(std::is_trivially_copyable_v<CommandOpDescriptor>);
static_assert(std::is_standard_layout_v<CommandOpDescriptor>);

inline constexpr CommandOpDescriptor kCommandOpTable[] = {
    // SceneEntity (1024 bucket)
    {CommandOpCode::SceneSpawnEntity, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep, 1u, 0u, 0x0101u, 0u},
    {CommandOpCode::SceneDestroyEntity, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0102u, 0u},
    {CommandOpCode::SceneSetParent, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0103u, 0u},
    {CommandOpCode::SceneSetLocalTransform, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0104u, 0u},
    {CommandOpCode::SceneSetEntityProps, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0105u, 0u},
    {CommandOpCode::SceneSetActive, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0106u, 0u},
    {CommandOpCode::SceneSetVisible, CommandFamily::SceneEntity, QuotaBucket::Scene, kDomainMaskFixedStep | kDomainMaskPresentationVisual, 0u, 0u, 0x0107u, 0u},

    // UiSystem (256 bucket)
    {CommandOpCode::UiBindInt32, CommandFamily::UiSystem, QuotaBucket::Ui, kDomainMaskAll, 0u, 0u, 0x0201u, 0u},
    {CommandOpCode::UiBindFloat32, CommandFamily::UiSystem, QuotaBucket::Ui, kDomainMaskAll, 0u, 0u, 0x0202u, 0u},
    {CommandOpCode::UiBindBool, CommandFamily::UiSystem, QuotaBucket::Ui, kDomainMaskAll, 0u, 0u, 0x0203u, 0u},
    {CommandOpCode::UiBindText, CommandFamily::UiSystem, QuotaBucket::Ui, kDomainMaskAll, 0u, 0u, 0x0204u, 0u},
    {CommandOpCode::UiWindowCommand, CommandFamily::UiSystem, QuotaBucket::Ui, kDomainMaskAll, 1u, 0u, 0x0205u, 0u},
    {CommandOpCode::UiLocaleSwitch, CommandFamily::UiSystem, QuotaBucket::Ui, kDomainMaskAll, 0u, 0u, 0x0206u, 0u},

    // VfxEffect (64 bucket)
    {CommandOpCode::VfxPlay, CommandFamily::VfxEffect, QuotaBucket::Vfx, kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 1u, 1u, 0x0301u, 8u},
    {CommandOpCode::VfxBurst, CommandFamily::VfxEffect, QuotaBucket::Vfx, kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0302u, 0u},
    {CommandOpCode::VfxDetach, CommandFamily::VfxEffect, QuotaBucket::Vfx, kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0303u, 0u},
    {CommandOpCode::VfxStopEmission, CommandFamily::VfxEffect, QuotaBucket::Vfx, kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0304u, 0u},
    {CommandOpCode::VfxRelease, CommandFamily::VfxEffect, QuotaBucket::Vfx, kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0305u, 0u},

    // Material
    {CommandOpCode::MaterialSetParam, CommandFamily::Material, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0401u, 0u},
    {CommandOpCode::MaterialClearParam, CommandFamily::Material, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0402u, 0u},
    {CommandOpCode::MaterialSetBatch, CommandFamily::Material, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0403u, 0u},

    // Tween
    {CommandOpCode::TweenSequence, CommandFamily::Tween, QuotaBucket::None, kDomainMaskAll, 1u, 0u, 0x0501u, 0u},
    {CommandOpCode::TweenPause, CommandFamily::Tween, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0502u, 0u},
    {CommandOpCode::TweenSeek, CommandFamily::Tween, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0503u, 0u},
    {CommandOpCode::TweenStop, CommandFamily::Tween, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0504u, 0u},
    {CommandOpCode::TweenComplete, CommandFamily::Tween, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0505u, 0u},

    // Component (1024 bucket)
    {CommandOpCode::ComponentAdd, CommandFamily::Component, QuotaBucket::Scene, kDomainMaskFixedStep, 1u, 0u, 0x0601u, 0u},
    {CommandOpCode::ComponentRemove, CommandFamily::Component, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0602u, 0u},
    {CommandOpCode::ComponentSetEnabled, CommandFamily::Component, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0603u, 0u},
    {CommandOpCode::ComponentSetFields, CommandFamily::Component, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0604u, 0u},

    // Sprite
    {CommandOpCode::SpriteBind, CommandFamily::Sprite, QuotaBucket::None, kDomainMaskAll, 0u, 1u, 0x0701u, 8u},
    {CommandOpCode::SpriteSetStyle, CommandFamily::Sprite, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0702u, 0u},
    {CommandOpCode::SpriteFlip, CommandFamily::Sprite, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0703u, 0u},
    {CommandOpCode::SpriteSubmitBatch, CommandFamily::Sprite, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 1u, 0x0704u, 8u},

    // Sorting
    {CommandOpCode::SortingSetGroup, CommandFamily::Sorting, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0801u, 0u},
    {CommandOpCode::SortingSetOrder, CommandFamily::Sorting, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0802u, 0u},
    {CommandOpCode::SortingInsertAtSlot, CommandFamily::Sorting, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0803u, 0u},

    // Geometry
    {CommandOpCode::GeometrySetPoints, CommandFamily::Geometry, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0901u, 0u},
    {CommandOpCode::GeometryAttachEndpoints, CommandFamily::Geometry, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0902u, 0u},
    {CommandOpCode::GeometryStopSampling, CommandFamily::Geometry, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0903u, 0u},

    // Mask
    {CommandOpCode::MaskPush, CommandFamily::Mask, QuotaBucket::None, kDomainMaskAll, 1u, 0u, 0x0A01u, 0u},
    {CommandOpCode::MaskBind, CommandFamily::Mask, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0A02u, 0u},
    {CommandOpCode::MaskPop, CommandFamily::Mask, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0A03u, 0u},

    // Prefab (1024 bucket)
    {CommandOpCode::PrefabPrewarm, CommandFamily::Prefab, QuotaBucket::Scene, kDomainMaskAll, 0u, 1u, 0x0B01u, 8u},
    {CommandOpCode::PrefabInstantiate, CommandFamily::Prefab, QuotaBucket::Scene, kDomainMaskFixedStep | kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 1u, 1u, 0x0B02u, 8u},
    {CommandOpCode::PrefabPatch, CommandFamily::Prefab, QuotaBucket::Scene, kDomainMaskFixedStep, 0u, 0u, 0x0B03u, 0u},
    {CommandOpCode::PrefabRetire, CommandFamily::Prefab, QuotaBucket::Scene, kDomainMaskAll, 0u, 0u, 0x0B04u, 0u},

    // Camera
    {CommandOpCode::CameraSetRequest, CommandFamily::Camera, QuotaBucket::None, kDomainMaskFixedStep | kDomainMaskPresentationVisual, 0u, 0u, 0x0C01u, 0u},
    {CommandOpCode::CameraFollow, CommandFamily::Camera, QuotaBucket::None, kDomainMaskFixedStep | kDomainMaskPresentationVisual, 0u, 0u, 0x0C02u, 0u},
    {CommandOpCode::CameraShake, CommandFamily::Camera, QuotaBucket::None, kDomainMaskFixedStep | kDomainMaskPresentationVisual, 0u, 0u, 0x0C03u, 0u},
    {CommandOpCode::CameraParallax, CommandFamily::Camera, QuotaBucket::None, kDomainMaskFixedStep | kDomainMaskPresentationVisual, 0u, 0u, 0x0C04u, 0u},

    // TimeEvent
    {CommandOpCode::TimeSetRate, CommandFamily::TimeEvent, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0D01u, 0u},
    {CommandOpCode::TimePause, CommandFamily::TimeEvent, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0D02u, 0u},
    {CommandOpCode::TimeRestart, CommandFamily::TimeEvent, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0D03u, 0u},
    {CommandOpCode::TimeSubscribe, CommandFamily::TimeEvent, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x0D04u, 0u},

    // Quality
    {CommandOpCode::QualityRequestTier, CommandFamily::Quality, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0E01u, 0u},

    // RenderTarget
    {CommandOpCode::RenderTargetCreate, CommandFamily::RenderTarget, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 1u, 0u, 0x0F01u, 0u},
    {CommandOpCode::RenderTargetRoute, CommandFamily::RenderTarget, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0F02u, 0u},
    {CommandOpCode::RenderTargetReadAsync, CommandFamily::RenderTarget, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0F03u, 0u},
    {CommandOpCode::RenderTargetRelease, CommandFamily::RenderTarget, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x0F04u, 0u},

    // DynamicDraw
    {CommandOpCode::DynamicDrawBegin, CommandFamily::DynamicDraw, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 1u, 0u, 0x1001u, 0u},
    {CommandOpCode::DynamicDrawSector, CommandFamily::DynamicDraw, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x1002u, 0u},
    {CommandOpCode::DynamicDrawPolyline, CommandFamily::DynamicDraw, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x1003u, 0u},
    {CommandOpCode::DynamicDrawEnd, CommandFamily::DynamicDraw, QuotaBucket::None, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x1004u, 0u},

    // Spine
    {CommandOpCode::SpinePlayTrack, CommandFamily::Spine, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x1101u, 0u},
    {CommandOpCode::SpineSetSkin, CommandFamily::Spine, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x1102u, 0u},
    {CommandOpCode::SpineBindSocket, CommandFamily::Spine, QuotaBucket::None, kDomainMaskAll, 1u, 0u, 0x1103u, 0u},
    {CommandOpCode::SpineSplitSlot, CommandFamily::Spine, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x1104u, 0u},

    // RmlUiPresentation (256 bucket)
    {CommandOpCode::RmlUiBindImage, CommandFamily::RmlUiPresentation, QuotaBucket::Ui, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x1201u, 0u},
    {CommandOpCode::RmlUiBindVisual, CommandFamily::RmlUiPresentation, QuotaBucket::Ui, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x1202u, 0u},
    {CommandOpCode::RmlUiUnbind, CommandFamily::RmlUiPresentation, QuotaBucket::Ui, kDomainMaskPresentationVisual | kDomainMaskUiIndependent, 0u, 0u, 0x1203u, 0u},

    // ScriptField (None bucket - fills mixed total 2048 without touching Scene/UI/VFX)
    {CommandOpCode::ScriptWriteFieldI64, CommandFamily::ScriptField, QuotaBucket::None, kDomainMaskFixedStep, 0u, 0u, 0x1301u, 0u},
    {CommandOpCode::ScriptWriteFieldF64, CommandFamily::ScriptField, QuotaBucket::None, kDomainMaskFixedStep, 0u, 0u, 0x1302u, 0u},
    {CommandOpCode::ScriptWriteFieldBool, CommandFamily::ScriptField, QuotaBucket::None, kDomainMaskFixedStep, 0u, 0u, 0x1303u, 0u},

    // Lifecycle
    {CommandOpCode::LifecycleLoadLevel, CommandFamily::Lifecycle, QuotaBucket::None, kDomainMaskFixedStep, 0u, 0u, 0x1401u, 0u},
    {CommandOpCode::LifecycleRestart, CommandFamily::Lifecycle, QuotaBucket::None, kDomainMaskFixedStep, 0u, 0u, 0x1402u, 0u},
    {CommandOpCode::LifecycleSetPaused, CommandFamily::Lifecycle, QuotaBucket::None, kDomainMaskFixedStep | kDomainMaskUiIndependent, 0u, 0u, 0x1403u, 0u},
    {CommandOpCode::LifecycleRetireScope, CommandFamily::Lifecycle, QuotaBucket::None, kDomainMaskAll, 0u, 0u, 0x1404u, 0u},
};

inline constexpr size_t kCommandOpTableCount = sizeof(kCommandOpTable) / sizeof(kCommandOpTable[0]);

[[nodiscard]] constexpr const CommandOpDescriptor* FindCommandOp(CommandOpCode op) noexcept {
    for (size_t i = 0u; i < kCommandOpTableCount; ++i) {
        if (kCommandOpTable[i].opCode == op) {
            return &kCommandOpTable[i];
        }
    }
    return nullptr;
}

[[nodiscard]] constexpr uint8_t RequestDomainToMask(RequestDomain domain) noexcept {
    switch (domain) {
        case RequestDomain::FixedStep:
            return kDomainMaskFixedStep;
        case RequestDomain::PresentationVisual:
            return kDomainMaskPresentationVisual;
        case RequestDomain::UiIndependent:
            return kDomainMaskUiIndependent;
        case RequestDomain::AssetAsync:
        case RequestDomain::ReadbackAsync:
        default:
            return 0u;
    }
}

// Deterministic compile-time FNV-1a 64-bit protocol digest covering version, limits,
// and every operation table entry (opCode, family, quota, domain mask, layout id).
[[nodiscard]] constexpr uint64_t ComputeCommandProtocolDigest64() noexcept {
    uint64_t h = kFnvOffsetBasis64;
    const auto mixU32 = [&](uint32_t v) noexcept {
        for (uint32_t i = 0u; i < 4u; ++i) {
            h ^= static_cast<uint64_t>((v >> (i * 8u)) & 0xFFu);
            h *= kFnvPrime64;
        }
    };
    mixU32(kMagicCommandBatch);
    mixU32((static_cast<uint32_t>(kCommandProtocolMajor) << 16u) | kCommandProtocolMinor);
    mixU32(kMaxSceneOpsPerStep);
    mixU32(kMaxUiOpsPerStep);
    mixU32(kMaxVfxOpsPerStep);
    mixU32(kMaxTotalOpsPerBatch);
    mixU32(kMaxInboundUiActionsPerStep);
    mixU32(kMaxScriptPersistentFields);
    mixU32(static_cast<uint32_t>(kCommandOpTableCount));
    for (size_t i = 0u; i < kCommandOpTableCount; ++i) {
        const CommandOpDescriptor& d = kCommandOpTable[i];
        mixU32((static_cast<uint32_t>(d.opCode) << 16u) | static_cast<uint32_t>(d.family));
        mixU32((static_cast<uint32_t>(d.quota) << 24u) | (static_cast<uint32_t>(d.allowedDomainMask) << 16u) |
               (static_cast<uint32_t>(d.createsLocalRef) << 8u) | static_cast<uint32_t>(d.requiresAssetGuid));
        mixU32((static_cast<uint32_t>(d.paramLayoutId) << 16u) | static_cast<uint32_t>(d.minParamBytes));
    }
    return h;
}

inline constexpr uint64_t kCommandProtocolDigest64 = ComputeCommandProtocolDigest64();
static_assert(kCommandProtocolDigest64 != 0u);

// Compile-time check: kCommandOpTable opcodes are strictly unique and ascending.
[[nodiscard]] constexpr bool VerifyCommandOpTableUniqueAscending() noexcept {
    for (size_t i = 0u; i < kCommandOpTableCount; ++i) {
        if (kCommandOpTable[i].opCode == CommandOpCode::Invalid ||
            kCommandOpTable[i].family == CommandFamily::Invalid) {
            return false;
        }
        if (kCommandOpTable[i].requiresAssetGuid != 0u && kCommandOpTable[i].minParamBytes < 8u) {
            return false;
        }
        if (i > 0u && static_cast<uint16_t>(kCommandOpTable[i].opCode) <=
                          static_cast<uint16_t>(kCommandOpTable[i - 1u].opCode)) {
            return false;
        }
    }
    return true;
}
static_assert(VerifyCommandOpTableUniqueAscending());

// ============================================================================
// Wire Batch Header, Command Record Header & Strided Parameter Slice
// ============================================================================

enum class TargetTag : uint8_t {
    Global = 0u,
    CommittedEntityUuid = 1u,
    CommittedHandle = 2u,
    BatchLocalRef = 3u, // Must reference an earlier creator command in the SAME batch!
    ComponentTarget = 4u,
    WindowSlot = 5u,
};

enum class ParamScalarType : uint8_t {
    None = 0u,
    BoolU8 = 1u,
    Int32 = 2u,
    Uint32 = 3u,
    Int64 = 4u,
    Uint64 = 5u,
    Float32 = 6u,
    Float64 = 7u,
    AssetGuid = 8u,
    EntityUuid = 9u,
    Vec2F32 = 10u,
    RgbaF32 = 11u,
    Affine2DF32 = 12u,
    Utf8Bytes = 13u,
};

[[nodiscard]] constexpr uint32_t ParamScalarByteWidth(ParamScalarType t) noexcept {
    switch (t) {
        case ParamScalarType::BoolU8:
        case ParamScalarType::Utf8Bytes:
            return 1u;
        case ParamScalarType::Int32:
        case ParamScalarType::Uint32:
        case ParamScalarType::Float32:
            return 4u;
        case ParamScalarType::Int64:
        case ParamScalarType::Uint64:
        case ParamScalarType::Float64:
        case ParamScalarType::AssetGuid:
        case ParamScalarType::Vec2F32:
            return 8u;
        case ParamScalarType::EntityUuid:
        case ParamScalarType::RgbaF32:
            return 16u;
        case ParamScalarType::Affine2DF32:
            return 24u;
        case ParamScalarType::None:
        default:
            return 0u;
    }
}

inline constexpr uint32_t kCommandBatchHeaderBytes = 80u;
inline constexpr uint32_t kCommandRecordHeaderBytes = 40u;
inline constexpr uint32_t kParamSliceHeaderBytes = 20u;

struct CommandBatchHeader {
    uint32_t magic = kMagicCommandBatch;
    uint16_t major = kCommandProtocolMajor;
    uint16_t minor = kCommandProtocolMinor;
    uint64_t protocolDigest = kCommandProtocolDigest64;
    uint32_t totalBytes = 0u;
    uint32_t recordCount = 0u;
    RequestDomain domain = RequestDomain::FixedStep;
    uint8_t flags = 0u;
    uint16_t reserved0 = 0u;
    uint32_t programVersion = 0u;
    uint64_t session = 0u;
    WorldKey world{};
    uint64_t stepOrRoundSeq = 0u;
    uint64_t batchSeq = 0u;
    uint64_t sourceEventKey = 0u;
    uint64_t reserved1 = 0u;
};

static_assert(sizeof(CommandBatchHeader) == kCommandBatchHeaderBytes);
static_assert(alignof(CommandBatchHeader) == 8u);
static_assert(offsetof(CommandBatchHeader, magic) == 0u);
static_assert(offsetof(CommandBatchHeader, major) == 4u);
static_assert(offsetof(CommandBatchHeader, minor) == 6u);
static_assert(offsetof(CommandBatchHeader, protocolDigest) == 8u);
static_assert(offsetof(CommandBatchHeader, totalBytes) == 16u);
static_assert(offsetof(CommandBatchHeader, recordCount) == 20u);
static_assert(offsetof(CommandBatchHeader, domain) == 24u);
static_assert(offsetof(CommandBatchHeader, flags) == 25u);
static_assert(offsetof(CommandBatchHeader, reserved0) == 26u);
static_assert(offsetof(CommandBatchHeader, programVersion) == 28u);
static_assert(offsetof(CommandBatchHeader, session) == 32u);
static_assert(offsetof(CommandBatchHeader, world) == 40u);
static_assert(offsetof(CommandBatchHeader, stepOrRoundSeq) == 48u);
static_assert(offsetof(CommandBatchHeader, batchSeq) == 56u);
static_assert(offsetof(CommandBatchHeader, sourceEventKey) == 64u);
static_assert(offsetof(CommandBatchHeader, reserved1) == 72u);
static_assert(std::is_trivially_copyable_v<CommandBatchHeader>);
static_assert(std::is_standard_layout_v<CommandBatchHeader>);

struct CommandRecordHeader {
    uint32_t recordBytes = kCommandRecordHeaderBytes;
    CommandFamily family = CommandFamily::Invalid;
    CommandOpCode opCode = CommandOpCode::Invalid;
    TargetTag targetTag = TargetTag::Global;
    uint8_t flags = 0u;
    uint16_t paramLayoutId = 0u;
    uint32_t batchOrdinal = 0u;       // 0-based index inside batch
    uint64_t requestId = 0u;          // Monotonic per-domain request id
    uint32_t targetLocalOrdinal = UINT32_MAX; // Valid when targetTag == BatchLocalRef
    uint32_t paramOffset = kCommandRecordHeaderBytes;
    uint32_t paramBytes = 0u;
    uint32_t reserved = 0u;
};

static_assert(sizeof(CommandRecordHeader) == kCommandRecordHeaderBytes);
static_assert(alignof(CommandRecordHeader) == 8u);
static_assert(offsetof(CommandRecordHeader, recordBytes) == 0u);
static_assert(offsetof(CommandRecordHeader, family) == 4u);
static_assert(offsetof(CommandRecordHeader, opCode) == 6u);
static_assert(offsetof(CommandRecordHeader, targetTag) == 8u);
static_assert(offsetof(CommandRecordHeader, flags) == 9u);
static_assert(offsetof(CommandRecordHeader, paramLayoutId) == 10u);
static_assert(offsetof(CommandRecordHeader, batchOrdinal) == 12u);
static_assert(offsetof(CommandRecordHeader, requestId) == 16u);
static_assert(offsetof(CommandRecordHeader, targetLocalOrdinal) == 24u);
static_assert(offsetof(CommandRecordHeader, paramOffset) == 28u);
static_assert(offsetof(CommandRecordHeader, paramBytes) == 32u);
static_assert(offsetof(CommandRecordHeader, reserved) == 36u);
static_assert(std::is_trivially_copyable_v<CommandRecordHeader>);
static_assert(std::is_standard_layout_v<CommandRecordHeader>);

struct ParamSliceHeader {
    ParamScalarType scalarType = ParamScalarType::None;
    uint8_t flags = 0u;
    uint16_t elementWidth = 0u;
    uint32_t elementCount = 0u;
    uint32_t strideBytes = 0u;
    uint32_t byteOffset = 0u;
    uint32_t byteLength = 0u;
};

static_assert(sizeof(ParamSliceHeader) == kParamSliceHeaderBytes);
static_assert(alignof(ParamSliceHeader) == 4u);
static_assert(offsetof(ParamSliceHeader, scalarType) == 0u);
static_assert(offsetof(ParamSliceHeader, flags) == 1u);
static_assert(offsetof(ParamSliceHeader, elementWidth) == 2u);
static_assert(offsetof(ParamSliceHeader, elementCount) == 4u);
static_assert(offsetof(ParamSliceHeader, strideBytes) == 8u);
static_assert(offsetof(ParamSliceHeader, byteOffset) == 12u);
static_assert(offsetof(ParamSliceHeader, byteLength) == 16u);
static_assert(std::is_trivially_copyable_v<ParamSliceHeader>);
static_assert(std::is_standard_layout_v<ParamSliceHeader>);

inline void EncodeCommandBatchHeader(const CommandBatchHeader& h, uint8_t out[kCommandBatchHeaderBytes]) noexcept {
    WriteLe32(out + 0u, h.magic);
    WriteLe16(out + 4u, h.major);
    WriteLe16(out + 6u, h.minor);
    WriteLe64(out + 8u, h.protocolDigest);
    WriteLe32(out + 16u, h.totalBytes);
    WriteLe32(out + 20u, h.recordCount);
    out[24u] = static_cast<uint8_t>(h.domain);
    out[25u] = h.flags;
    WriteLe16(out + 26u, h.reserved0);
    WriteLe32(out + 28u, h.programVersion);
    WriteLe64(out + 32u, h.session);
    WriteLe64(out + 40u, h.world.raw);
    WriteLe64(out + 48u, h.stepOrRoundSeq);
    WriteLe64(out + 56u, h.batchSeq);
    WriteLe64(out + 64u, h.sourceEventKey);
    WriteLe64(out + 72u, h.reserved1);
}

[[nodiscard]] inline CommandBatchHeader DecodeCommandBatchHeader(const uint8_t in[kCommandBatchHeaderBytes]) noexcept {
    CommandBatchHeader h{};
    h.magic = ReadLe32(in + 0u);
    h.major = ReadLe16(in + 4u);
    h.minor = ReadLe16(in + 6u);
    h.protocolDigest = ReadLe64(in + 8u);
    h.totalBytes = ReadLe32(in + 16u);
    h.recordCount = ReadLe32(in + 20u);
    h.domain = static_cast<RequestDomain>(in[24u]);
    h.flags = in[25u];
    h.reserved0 = ReadLe16(in + 26u);
    h.programVersion = ReadLe32(in + 28u);
    h.session = ReadLe64(in + 32u);
    h.world = WorldKey{ReadLe64(in + 40u)};
    h.stepOrRoundSeq = ReadLe64(in + 48u);
    h.batchSeq = ReadLe64(in + 56u);
    h.sourceEventKey = ReadLe64(in + 64u);
    h.reserved1 = ReadLe64(in + 72u);
    return h;
}

inline void EncodeCommandRecordHeader(const CommandRecordHeader& r,
                                      uint8_t out[kCommandRecordHeaderBytes]) noexcept {
    WriteLe32(out + 0u, r.recordBytes);
    WriteLe16(out + 4u, static_cast<uint16_t>(r.family));
    WriteLe16(out + 6u, static_cast<uint16_t>(r.opCode));
    out[8u] = static_cast<uint8_t>(r.targetTag);
    out[9u] = r.flags;
    WriteLe16(out + 10u, r.paramLayoutId);
    WriteLe32(out + 12u, r.batchOrdinal);
    WriteLe64(out + 16u, r.requestId);
    WriteLe32(out + 24u, r.targetLocalOrdinal);
    WriteLe32(out + 28u, r.paramOffset);
    WriteLe32(out + 32u, r.paramBytes);
    WriteLe32(out + 36u, r.reserved);
}

[[nodiscard]] inline CommandRecordHeader DecodeCommandRecordHeader(
    const uint8_t in[kCommandRecordHeaderBytes]) noexcept {
    CommandRecordHeader r{};
    r.recordBytes = ReadLe32(in + 0u);
    r.family = static_cast<CommandFamily>(ReadLe16(in + 4u));
    r.opCode = static_cast<CommandOpCode>(ReadLe16(in + 6u));
    r.targetTag = static_cast<TargetTag>(in[8u]);
    r.flags = in[9u];
    r.paramLayoutId = ReadLe16(in + 10u);
    r.batchOrdinal = ReadLe32(in + 12u);
    r.requestId = ReadLe64(in + 16u);
    r.targetLocalOrdinal = ReadLe32(in + 24u);
    r.paramOffset = ReadLe32(in + 28u);
    r.paramBytes = ReadLe32(in + 32u);
    r.reserved = ReadLe32(in + 36u);
    return r;
}

inline void EncodeParamSliceHeader(const ParamSliceHeader& s, uint8_t out[kParamSliceHeaderBytes]) noexcept {
    out[0u] = static_cast<uint8_t>(s.scalarType);
    out[1u] = s.flags;
    WriteLe16(out + 2u, s.elementWidth);
    WriteLe32(out + 4u, s.elementCount);
    WriteLe32(out + 8u, s.strideBytes);
    WriteLe32(out + 12u, s.byteOffset);
    WriteLe32(out + 16u, s.byteLength);
}

[[nodiscard]] inline ParamSliceHeader DecodeParamSliceHeader(const uint8_t in[kParamSliceHeaderBytes]) noexcept {
    ParamSliceHeader s{};
    s.scalarType = static_cast<ParamScalarType>(in[0u]);
    s.flags = in[1u];
    s.elementWidth = ReadLe16(in + 2u);
    s.elementCount = ReadLe32(in + 4u);
    s.strideBytes = ReadLe32(in + 8u);
    s.byteOffset = ReadLe32(in + 12u);
    s.byteLength = ReadLe32(in + 16u);
    return s;
}

// Validates a strided parameter slice inside a param buffer (script-bridge.md §2).
[[nodiscard]] inline bool ValidateParamSlice(const ParamSliceHeader& slice,
                                             const uint8_t* paramData,
                                             size_t paramSize,
                                             FirstError& outErr) noexcept {
    outErr = FirstError{};
    const uint32_t expectedWidth = ParamScalarByteWidth(slice.scalarType);
    if (expectedWidth == 0u || slice.flags != 0u || slice.elementWidth != expectedWidth ||
        slice.strideBytes < expectedWidth) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode);
        return false;
    }
    if (CheckByteRange(paramSize, slice.byteOffset, slice.byteLength) != RangeCheckStatus::Ok ||
        CheckStridedRange(slice.byteLength, 0u, slice.elementCount, slice.strideBytes) != RangeCheckStatus::Ok) {
        outErr = FirstError::Make(ContractError::SizeOverflow, ErrorStage::WireDecode, 0u, UINT32_MAX, slice.byteOffset);
        return false;
    }
    uint64_t exactBytes = 0u;
    if (!CheckedMulU64(slice.elementCount, slice.strideBytes, exactBytes) || exactBytes != slice.byteLength) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, 0u, UINT32_MAX,
                                  slice.byteOffset);
        return false;
    }
    if (slice.elementCount == 0u) {
        return true;
    }
    if (paramData == nullptr) {
        outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode);
        return false;
    }
    const uint8_t* base = paramData + slice.byteOffset;
    for (uint32_t i = 0u; i < slice.elementCount; ++i) {
        const uint8_t* elem = base + static_cast<size_t>(i) * slice.strideBytes;
        switch (slice.scalarType) {
            case ParamScalarType::BoolU8:
                if (elem[0] > 1u) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                              slice.byteOffset + i * slice.strideBytes);
                    return false;
                }
                break;
            case ParamScalarType::Float32:
                if (!IsFiniteF32(ReadLeF32(elem))) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                              slice.byteOffset + i * slice.strideBytes);
                    return false;
                }
                break;
            case ParamScalarType::Float64:
                if (!IsFiniteF64(ReadLeF64(elem))) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                              slice.byteOffset + i * slice.strideBytes);
                    return false;
                }
                break;
            case ParamScalarType::AssetGuid:
                if (ReadLe64(elem) == 0u) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                              slice.byteOffset + i * slice.strideBytes);
                    return false;
                }
                break;
            case ParamScalarType::EntityUuid:
                if (ReadLe64(elem) == 0u && ReadLe64(elem + 8u) == 0u) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                              slice.byteOffset + i * slice.strideBytes);
                    return false;
                }
                break;
            case ParamScalarType::Vec2F32:
                if (!IsFiniteF32(ReadLeF32(elem)) || !IsFiniteF32(ReadLeF32(elem + 4u))) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                              slice.byteOffset + i * slice.strideBytes);
                    return false;
                }
                break;
            case ParamScalarType::RgbaF32:
                for (uint32_t c = 0u; c < 4u; ++c) {
                    if (!IsFiniteF32(ReadLeF32(elem + c * 4u))) {
                        outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                                  slice.byteOffset + i * slice.strideBytes + c * 4u);
                        return false;
                    }
                }
                break;
            case ParamScalarType::Affine2DF32:
                for (uint32_t m = 0u; m < 6u; ++m) {
                    if (!IsFiniteF32(ReadLeF32(elem + m * 4u))) {
                        outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, i,
                                                  slice.byteOffset + i * slice.strideBytes + m * 4u);
                        return false;
                    }
                }
                break;
            default:
                break;
        }
    }
    if (slice.scalarType == ParamScalarType::Utf8Bytes && slice.strideBytes == 1u) {
        if (!IsValidUtf8(base, slice.elementCount)) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, 0u, UINT32_MAX,
                                      slice.byteOffset);
            return false;
        }
    }
    return true;
}

// ============================================================================
// Batch Quota Counter & Wire Batch Validator / Builder
// ============================================================================

struct BatchQuotaCounters {
    uint32_t totalOps = 0u;
    uint32_t sceneOps = 0u;
    uint32_t uiOps = 0u;
    uint32_t vfxOps = 0u;
    uint32_t payloadBytes = 0u;

    [[nodiscard]] constexpr ContractError TryReserve(QuotaBucket bucket,
                                                     uint32_t extraBytes,
                                                     uint32_t& outRequired,
                                                     uint32_t& outAvailable) noexcept {
        outRequired = 0u;
        outAvailable = 0u;
        if (totalOps >= kMaxTotalOpsPerBatch) {
            outRequired = totalOps + 1u;
            outAvailable = kMaxTotalOpsPerBatch;
            return ContractError::OutOfCapacity;
        }
        switch (bucket) {
            case QuotaBucket::Scene:
                if (sceneOps >= kMaxSceneOpsPerStep) {
                    outRequired = sceneOps + 1u;
                    outAvailable = kMaxSceneOpsPerStep;
                    return ContractError::OutOfCapacity;
                }
                break;
            case QuotaBucket::Ui:
                if (uiOps >= kMaxUiOpsPerStep) {
                    outRequired = uiOps + 1u;
                    outAvailable = kMaxUiOpsPerStep;
                    return ContractError::OutOfCapacity;
                }
                break;
            case QuotaBucket::Vfx:
                if (vfxOps >= kMaxVfxOpsPerStep) {
                    outRequired = vfxOps + 1u;
                    outAvailable = kMaxVfxOpsPerStep;
                    return ContractError::OutOfCapacity;
                }
                break;
            case QuotaBucket::None:
            default:
                break;
        }
        if (extraBytes > kMaxBatchPayloadBytes || payloadBytes > kMaxBatchPayloadBytes - extraBytes) {
            outRequired = extraBytes > UINT32_MAX - payloadBytes ? UINT32_MAX : payloadBytes + extraBytes;
            outAvailable = kMaxBatchPayloadBytes;
            return ContractError::OutOfCapacity;
        }
        ++totalOps;
        if (bucket == QuotaBucket::Scene) ++sceneOps;
        if (bucket == QuotaBucket::Ui) ++uiOps;
        if (bucket == QuotaBucket::Vfx) ++vfxOps;
        payloadBytes += extraBytes;
        return ContractError::Ok;
    }
};

// Validates a complete canonical command batch wire buffer against an expected execution context.
// Checks protocol version/digest, session/world/programVersion, exact quotas (1024/256/64/2048),
// domain permissions, non-zero required AssetGUID, and strictly backward-only batch-local refs.
[[nodiscard]] inline bool ValidateCommandBatchWire(const uint8_t* data,
                                                   size_t size,
                                                   const ExecutionContextIdentity& expectedCtx,
                                                   CommandBatchHeader& outHeader,
                                                   BatchQuotaCounters& outCounters,
                                                   FirstError& outErr) noexcept {
    outHeader = CommandBatchHeader{};
    outCounters = BatchQuotaCounters{};
    outErr = FirstError{};

    if (data == nullptr || size < kCommandBatchHeaderBytes || size > kMaxBatchPayloadBytes) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, 0u, UINT32_MAX, 0u);
        return false;
    }

    const CommandBatchHeader h = DecodeCommandBatchHeader(data);
    if (h.magic != kMagicCommandBatch || h.reserved0 != 0u || h.reserved1 != 0u || h.flags != 0u) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, 0u, UINT32_MAX, 0u);
        return false;
    }
    if (h.major != kCommandProtocolMajor || h.minor != kCommandProtocolMinor ||
        h.protocolDigest != kCommandProtocolDigest64) {
        outErr = FirstError::Make(ContractError::VersionMismatch, ErrorStage::WireDecode, 0u, UINT32_MAX, 4u);
        return false;
    }
    if (h.totalBytes != size) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, 0u, UINT32_MAX, 16u);
        return false;
    }
    if (h.recordCount > kMaxTotalOpsPerBatch) {
        outErr = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::WireDecode, 0u, UINT32_MAX, 20u, 0u, 0u,
                                  h.recordCount, kMaxTotalOpsPerBatch);
        return false;
    }
    if (!expectedCtx.IsValid() || h.session != expectedCtx.session || h.world != expectedCtx.world) {
        outErr = FirstError::Make(ContractError::CrossContext, ErrorStage::FixedStepPreflight, 0u, UINT32_MAX, 32u);
        return false;
    }
    if (h.programVersion != expectedCtx.programVersion) {
        outErr = FirstError::Make(ContractError::VersionMismatch, ErrorStage::FixedStepPreflight, 0u, UINT32_MAX, 28u);
        return false;
    }

    const uint8_t domMask = RequestDomainToMask(h.domain);
    if (domMask == 0u) {
        outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 0u, UINT32_MAX, 24u);
        return false;
    }

    // Track which earlier batch ordinals created valid batch-local references.
    uint8_t localCreatorFlags[kMaxTotalOpsPerBatch]{};
    BatchQuotaCounters counters{};
    counters.payloadBytes = kCommandBatchHeaderBytes;

    size_t cursor = kCommandBatchHeaderBytes;
    for (uint32_t i = 0u; i < h.recordCount; ++i) {
        const uint32_t opIndex1 = i + 1u;
        if (CheckByteRange(size, cursor, kCommandRecordHeaderBytes) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, opIndex1, i,
                                      static_cast<uint32_t>(cursor));
            return false;
        }
        const CommandRecordHeader rec = DecodeCommandRecordHeader(data + cursor);
        if (rec.flags != 0u || rec.reserved != 0u || rec.batchOrdinal != i || rec.requestId == 0u ||
            rec.recordBytes < kCommandRecordHeaderBytes ||
            CheckByteRange(size, cursor, rec.recordBytes) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, opIndex1, i,
                                      static_cast<uint32_t>(cursor));
            return false;
        }
        if (rec.paramOffset != kCommandRecordHeaderBytes ||
            rec.paramBytes != rec.recordBytes - kCommandRecordHeaderBytes) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, opIndex1, i,
                                      static_cast<uint32_t>(cursor + 28u));
            return false;
        }

        const CommandOpDescriptor* desc = FindCommandOp(rec.opCode);
        if (desc == nullptr || desc->family != rec.family || rec.paramLayoutId != desc->paramLayoutId) {
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::WireDecode, opIndex1, i,
                                      static_cast<uint32_t>(cursor + 4u));
            return false;
        }
        if ((desc->allowedDomainMask & domMask) == 0u) {
            outErr = FirstError::Make(ContractError::InvalidState, ErrorStage::FixedStepPreflight, opIndex1, i,
                                      static_cast<uint32_t>(cursor + 6u));
            return false;
        }
        if (rec.paramBytes < desc->minParamBytes) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, opIndex1, i,
                                      static_cast<uint32_t>(cursor + 32u));
            return false;
        }

        // Enforce strict backward-only batch-local reference targeting an earlier creator op.
        if (rec.targetTag == TargetTag::BatchLocalRef) {
            if (rec.targetLocalOrdinal >= i || localCreatorFlags[rec.targetLocalOrdinal] == 0u) {
                outErr = FirstError::Make(ContractError::InvalidHandle, ErrorStage::FixedStepPreflight, opIndex1, i,
                                          static_cast<uint32_t>(cursor + 24u));
                return false;
            }
        } else if (static_cast<uint8_t>(rec.targetTag) > static_cast<uint8_t>(TargetTag::WindowSlot)) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, opIndex1, i,
                                      static_cast<uint32_t>(cursor + 8u));
            return false;
        }

        // Enforce non-zero AssetGUID at start of param block when required by the operation.
        if (desc->requiresAssetGuid != 0u) {
            const AssetGUID guid{ReadLe64(data + cursor + rec.paramOffset)};
            if (!guid.IsValid()) {
                outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::FixedStepPreflight, opIndex1, i,
                                          static_cast<uint32_t>(cursor + rec.paramOffset), 0u);
                return false;
            }
        }

        uint32_t req = 0u;
        uint32_t avail = 0u;
        const ContractError quotaErr = counters.TryReserve(desc->quota, rec.recordBytes, req, avail);
        if (quotaErr != ContractError::Ok) {
            outErr = FirstError::Make(quotaErr, ErrorStage::FixedStepPreflight, opIndex1, i,
                                      static_cast<uint32_t>(cursor), 0u, 0u, req, avail);
            return false;
        }

        localCreatorFlags[i] = desc->createsLocalRef;
        cursor += rec.recordBytes;
    }

    if (cursor != size) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, 0u, UINT32_MAX,
                                  static_cast<uint32_t>(cursor));
        return false;
    }

    outHeader = h;
    outCounters = counters;
    return true;
}

// Caller-backed, zero-allocation wire batch builder enforcing quotas, local-ref validity,
// and immutable first-error latching (script-bridge.md §4: once an error is latched,
// subsequent append calls are rejected without overwriting the first error).
class CommandBatchWriter {
public:
    CommandBatchWriter(uint8_t* buffer, size_t capacityBytes, const CommandBatchHeader& initialHeader) noexcept
        : m_buf(buffer), m_cap(capacityBytes), m_header(initialHeader) {
        m_header.magic = kMagicCommandBatch;
        m_header.major = kCommandProtocolMajor;
        m_header.minor = kCommandProtocolMinor;
        m_header.protocolDigest = kCommandProtocolDigest64;
        m_header.recordCount = 0u;
        m_header.totalBytes = kCommandBatchHeaderBytes;
        m_header.flags = 0u;
        m_header.reserved0 = 0u;
        m_header.reserved1 = 0u;
        if (m_buf == nullptr || m_cap < kCommandBatchHeaderBytes) {
            const uint32_t cap32 = m_cap > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(m_cap);
            m_latch.TryLatch(FirstError::Make(ContractError::BufferTooSmall, ErrorStage::BatchEncode, 0u, UINT32_MAX,
                                              0u, 0u, 0u, kCommandBatchHeaderBytes, cap32));
        } else {
            m_cursor = kCommandBatchHeaderBytes;
            m_counters.payloadBytes = kCommandBatchHeaderBytes;
            EncodeCommandBatchHeader(m_header, m_buf);
        }
    }

    [[nodiscard]] bool AppendCommand(CommandOpCode opCode,
                                     TargetTag targetTag,
                                     uint32_t targetLocalOrdinal,
                                     uint64_t requestId,
                                     const uint8_t* paramData,
                                     uint32_t paramBytes,
                                     LocalTempRef* outCreatedRef = nullptr) noexcept {
        if (outCreatedRef != nullptr) {
            *outCreatedRef = LocalTempRef{};
        }
        // Never allow appending after first error; preserve the latched first error.
        if (m_latch.HasError()) {
            return false;
        }
        const uint32_t ordinal = m_header.recordCount;
        const uint32_t opIndex1 = ordinal + 1u;
        const CommandOpDescriptor* desc = FindCommandOp(opCode);
        if (desc == nullptr) {
            m_latch.TryLatch(FirstError::Make(ContractError::IncompatibleContent, ErrorStage::BatchEncode, opIndex1,
                                              ordinal, static_cast<uint32_t>(m_cursor)));
            return false;
        }
        const uint8_t domMask = RequestDomainToMask(m_header.domain);
        if ((desc->allowedDomainMask & domMask) == 0u) {
            m_latch.TryLatch(FirstError::Make(ContractError::InvalidState, ErrorStage::BatchEncode, opIndex1, ordinal,
                                              static_cast<uint32_t>(m_cursor)));
            return false;
        }
        if (requestId == 0u || (paramBytes > 0u && paramData == nullptr) || paramBytes < desc->minParamBytes) {
            m_latch.TryLatch(FirstError::Make(ContractError::InvalidArgument, ErrorStage::BatchEncode, opIndex1,
                                              ordinal, static_cast<uint32_t>(m_cursor)));
            return false;
        }
        if (targetTag == TargetTag::BatchLocalRef) {
            if (targetLocalOrdinal >= ordinal || m_localCreators[targetLocalOrdinal] == 0u) {
                m_latch.TryLatch(FirstError::Make(ContractError::InvalidHandle, ErrorStage::BatchEncode, opIndex1,
                                                  ordinal, static_cast<uint32_t>(m_cursor)));
                return false;
            }
        } else if (static_cast<uint8_t>(targetTag) > static_cast<uint8_t>(TargetTag::WindowSlot)) {
            m_latch.TryLatch(FirstError::Make(ContractError::InvalidEncoding, ErrorStage::BatchEncode, opIndex1,
                                              ordinal, static_cast<uint32_t>(m_cursor)));
            return false;
        }
        if (desc->requiresAssetGuid != 0u) {
            const AssetGUID guid{ReadLe64(paramData)};
            if (!guid.IsValid()) {
                m_latch.TryLatch(FirstError::Make(ContractError::InvalidArgument, ErrorStage::BatchEncode, opIndex1,
                                                  ordinal, static_cast<uint32_t>(m_cursor), 0u));
                return false;
            }
        }

        uint32_t recBytes = 0u;
        if (!CheckedAddU32(kCommandRecordHeaderBytes, paramBytes, recBytes)) {
            m_latch.TryLatch(FirstError::Make(ContractError::SizeOverflow, ErrorStage::BatchEncode, opIndex1, ordinal,
                                              static_cast<uint32_t>(m_cursor)));
            return false;
        }

        // Preflight buffer capacity BEFORE mutating m_counters so a BufferTooSmall failure
        // leaves Counters(), RecordCount(), and BytesWritten() completely untouched.
        if (CheckByteRange(m_cap, m_cursor, recBytes) != RangeCheckStatus::Ok) {
            uint64_t reqBytes64 = 0u;
            const uint32_t reqBytes =
                (CheckedAddU64(static_cast<uint64_t>(m_cursor), recBytes, reqBytes64) && reqBytes64 <= UINT32_MAX)
                    ? static_cast<uint32_t>(reqBytes64)
                    : UINT32_MAX;
            const uint32_t cap32 = m_cap > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(m_cap);
            m_latch.TryLatch(FirstError::Make(ContractError::BufferTooSmall, ErrorStage::BatchEncode, opIndex1, ordinal,
                                              static_cast<uint32_t>(m_cursor), 0u, 0u, reqBytes, cap32));
            return false;
        }

        uint32_t req = 0u;
        uint32_t avail = 0u;
        const ContractError quotaErr = m_counters.TryReserve(desc->quota, recBytes, req, avail);
        if (quotaErr != ContractError::Ok) {
            m_latch.TryLatch(FirstError::Make(quotaErr, ErrorStage::BatchEncode, opIndex1, ordinal,
                                              static_cast<uint32_t>(m_cursor), 0u, 0u, req, avail));
            return false;
        }

        CommandRecordHeader rec{};
        rec.recordBytes = recBytes;
        rec.family = desc->family;
        rec.opCode = desc->opCode;
        rec.targetTag = targetTag;
        rec.flags = 0u;
        rec.paramLayoutId = desc->paramLayoutId;
        rec.batchOrdinal = ordinal;
        rec.requestId = requestId;
        rec.targetLocalOrdinal = targetTag == TargetTag::BatchLocalRef ? targetLocalOrdinal : UINT32_MAX;
        rec.paramOffset = kCommandRecordHeaderBytes;
        rec.paramBytes = paramBytes;
        rec.reserved = 0u;

        EncodeCommandRecordHeader(rec, m_buf + m_cursor);
        if (paramBytes > 0u) {
            memcpy(m_buf + m_cursor + kCommandRecordHeaderBytes, paramData, paramBytes);
        }
        m_localCreators[ordinal] = desc->createsLocalRef;
        m_cursor += recBytes;
        ++m_header.recordCount;
        m_header.totalBytes = static_cast<uint32_t>(m_cursor);
        EncodeCommandBatchHeader(m_header, m_buf);

        if (outCreatedRef != nullptr && desc->createsLocalRef != 0u) {
            *outCreatedRef = LocalTempRef{ordinal, 0u};
        }
        return true;
    }

    // Allows caller pre-validation (e.g., scale == 0) to latch the first error on this batch.
    constexpr bool LatchFault(const FirstError& err) noexcept { return m_latch.TryLatch(err); }

    [[nodiscard]] constexpr bool HasError() const noexcept { return m_latch.HasError(); }
    [[nodiscard]] constexpr const FirstError& First() const noexcept { return m_latch.First(); }
    [[nodiscard]] constexpr uint32_t RecordCount() const noexcept { return m_header.recordCount; }
    [[nodiscard]] constexpr size_t BytesWritten() const noexcept { return m_cursor; }
    [[nodiscard]] constexpr const BatchQuotaCounters& Counters() const noexcept { return m_counters; }

private:
    uint8_t* m_buf = nullptr;
    size_t m_cap = 0u;
    size_t m_cursor = 0u;
    CommandBatchHeader m_header{};
    BatchQuotaCounters m_counters{};
    FirstErrorLatch m_latch{};
    uint8_t m_localCreators[kMaxTotalOpsPerBatch]{};
};

} // namespace nova::presentation::contract
