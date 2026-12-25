options gen2
module nova_runtime2d shared public

// ============================================================================
// Unified G13/G14 Runtime-2D Script Contract for Standalone Nano AOT
// (Zero compiler frontend; matches script_bridge_das.cpp API 1:1)
// ============================================================================

let public SCRIPT_SHAPE_SPRITE = 0
let public SCRIPT_SHAPE_SDF_RECT = 1

let public SCRIPT_BLEND_ALPHA = 0
let public SCRIPT_BLEND_OPAQUE = 1
let public SCRIPT_BLEND_ADDITIVE = 2
let public SCRIPT_BLEND_PREMUL = 3
let public SCRIPT_BLEND_MULTIPLY = 4

let public SCRIPT_SAMPLER_LINEAR = 0
let public SCRIPT_SAMPLER_NEAREST = 1

let public SCRIPT_UI_LAYER_OVERLAY = 0
let public SCRIPT_UI_LAYER_MODAL = 1
let public SCRIPT_UI_LAYER_EXCLUSIVE = 2

let public SCRIPT_UI_WIN_PUSH = 0
let public SCRIPT_UI_WIN_POP = 1
let public SCRIPT_UI_WIN_CLOSE = 2
let public SCRIPT_UI_WIN_POP_TO = 3

let public SCRIPT_CLOCK_FIXED = 1
let public SCRIPT_CLOCK_VISUAL = 2
let public SCRIPT_CLOCK_UI = 3
let public SCRIPT_CLOCK_INSTANCE = 4

let public SCRIPT_TWEEN_PAUSE = 0
let public SCRIPT_TWEEN_SEEK = 1
let public SCRIPT_TWEEN_STOP = 2
let public SCRIPT_TWEEN_COMPLETE = 3

let public SCRIPT_RECEIPT_NONE = 0
let public SCRIPT_RECEIPT_STAGED = 1
let public SCRIPT_RECEIPT_PENDING = 2
let public SCRIPT_RECEIPT_READY = 3
let public SCRIPT_RECEIPT_FAILED = 4
let public SCRIPT_RECEIPT_CANCELED = 5
let public SCRIPT_RECEIPT_STALE = 6
let public SCRIPT_RECEIPT_PUBLISHED = 7

let public SCRIPT_ERR_OK = 0
let public SCRIPT_ERR_INVALID_ARGUMENT = 1
let public SCRIPT_ERR_NOT_FOUND = 2
let public SCRIPT_ERR_ALREADY_EXISTS = 3
let public SCRIPT_ERR_OUT_OF_CAPACITY = 4
let public SCRIPT_ERR_CYCLIC_DEPENDENCY = 5
let public SCRIPT_ERR_MISSING_DEPENDENCY = 6
let public SCRIPT_ERR_INVALID_HANDLE = 7
let public SCRIPT_ERR_INVALID_STATE = 8
let public SCRIPT_ERR_VERSION_MISMATCH = 9
let public SCRIPT_ERR_COMPILE_FAILED = 10
let public SCRIPT_ERR_IO_ERROR = 11
let public SCRIPT_ERR_UNSUPPORTED_PLATFORM = 12
let public SCRIPT_ERR_DEVICE_LOST = 13
let public SCRIPT_ERR_SURFACE_LOST = 14
let public SCRIPT_ERR_INTERNAL_ERROR = 15
let public SCRIPT_ERR_CANCELED = 16
let public SCRIPT_ERR_QUOTA_EXCEEDED = 17
let public SCRIPT_ERR_INCOMPATIBLE_CONTENT = 18
let public SCRIPT_ERR_OUT_OF_MEMORY = 19
let public SCRIPT_ERR_SIZE_OVERFLOW = 20
let public SCRIPT_ERR_INVALID_ALIGNMENT = 21
let public SCRIPT_ERR_CROSS_CONTEXT = 22
let public SCRIPT_ERR_DUPLICATE_KEY = 23
let public SCRIPT_ERR_INVALID_ENCODING = 24
let public SCRIPT_ERR_OVERFLOW = 25
let public SCRIPT_ERR_SINGULAR_MATRIX = 26
let public SCRIPT_ERR_STALE_LEASE = 27
let public SCRIPT_ERR_BUFFER_TOO_SMALL = 28

let kPresentationProtocolDigest = "9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3"

// ============================================================================
// Legacy Runtime2DStepCtx (retained during G13 -> G14 transition)
// ============================================================================

struct Runtime2DStepCtx {
    simTick : uint64
    moveX : float
    moveY : float
    levelId : uint
    jumpPressed : int
    primaryPressed : int
    secondaryPressed : int
    uiActionClicked : int

    fieldIds : uint64[16]
    fieldValues : int64[16]
    fieldCount : uint

    // Defaults are lookup-only. Only explicit writes belong to the state transaction.
    defaultIds : uint64[16]
    defaultValues : int64[16]
    defaultCount : uint

    scoreDelta : int
    progressDelta : int
    speedMultiplier : float
    requestLevelAdvance : int
    statusUpdated : int
    statusText : string
}

def public get_field(ctx : Runtime2DStepCtx; fieldId : int64; defaultValue : int64) : int64 {
    let id = uint64(fieldId)
    let n = ctx.fieldCount < 16u ? int(ctx.fieldCount) : 16
    for (i in range(n)) {
        if (ctx.fieldIds[i] == id) {
            return ctx.fieldValues[i]
        }
    }
    let defaults = ctx.defaultCount < 16u ? int(ctx.defaultCount) : 16
    for (i in range(defaults)) {
        if (ctx.defaultIds[i] == id) {
            return ctx.defaultValues[i]
        }
    }
    return defaultValue
}

def public set_field(var ctx : Runtime2DStepCtx; fieldId : int64; value : int64) {
    // An out-of-range count marks the entire candidate invalid until the host discards it.
    if (ctx.fieldCount > 16u) {
        return
    }
    let id = uint64(fieldId)
    let n = int(ctx.fieldCount)
    for (i in range(n)) {
        if (ctx.fieldIds[i] == id) {
            ctx.fieldValues[i] = value
            return
        }
    }
    if (ctx.fieldCount < 16u) {
        let idx = int(ctx.fieldCount)
        ctx.fieldIds[idx] = id
        ctx.fieldValues[idx] = value
        ctx.fieldCount = ctx.fieldCount + 1u
    } else {
        ctx.fieldCount = 17u
    }
}

def public add_score(var ctx : Runtime2DStepCtx; delta : int) {
    ctx.scoreDelta += delta
}

def public add_progress(var ctx : Runtime2DStepCtx; delta : int) {
    ctx.progressDelta += delta
}

def public set_speed_mult(var ctx : Runtime2DStepCtx; mult : float) {
    if (mult > 0.0f && mult <= 10.0f) {
        ctx.speedMultiplier = mult
    }
}

def public request_next_level(var ctx : Runtime2DStepCtx) {
    ctx.requestLevelAdvance = 1
}

def public set_status(var ctx : Runtime2DStepCtx; text : string) {
    ctx.statusText = text
    ctx.statusUpdated = 1
}

def public sim_tick(ctx : Runtime2DStepCtx) : int64 {
    return int64(ctx.simTick)
}

def public level_id(ctx : Runtime2DStepCtx) : int {
    return int(ctx.levelId)
}

def public move_x(ctx : Runtime2DStepCtx) : float {
    return ctx.moveX
}

def public move_y(ctx : Runtime2DStepCtx) : float {
    return ctx.moveY
}

def public jump_pressed(ctx : Runtime2DStepCtx) : bool {
    return ctx.jumpPressed != 0
}

def public primary_pressed(ctx : Runtime2DStepCtx) : bool {
    return ctx.primaryPressed != 0
}

def public secondary_pressed(ctx : Runtime2DStepCtx) : bool {
    return ctx.secondaryPressed != 0
}

def public ui_action_clicked(ctx : Runtime2DStepCtx) : bool {
    return ctx.uiActionClicked != 0
}

// ============================================================================
// Unified G13/G14 Runtime2DWorldCtx (5 Core Primitive Groups; 512 Entity Cap)
// ============================================================================

struct WorldActionState {
    actionId : uint64
    x : float
    y : float
    held : int
    justPressed : int
    justReleased : int
    buffered : int
}

struct WorldPointerState {
    pointerId : uint64
    logicalX : float
    logicalY : float
    worldX : float
    worldY : float
    wheelDeltaX : float
    wheelDeltaY : float
    primaryDown : int
    primaryJustPressed : int
    secondaryDown : int
    secondaryJustPressed : int
    middleDown : int
    hovered : int
    isTouch : int
    active : int
}

struct WorldUiActionEvent {
    sequence : uint64
    actionId : uint
    windowId : string
    actionName : string
    sourceId : string
    argUtf8 : string
}

struct WorldEntitySnapshot {
    uuidHigh : uint64
    uuidLow : uint64
    parentUuidHigh : uint64
    parentUuidLow : uint64
    kind : uint
    flags : uint
    localX : float
    localY : float
    localRotation : float
    localScaleX : float
    localScaleY : float
    worldX : float
    worldY : float
    worldRotation : float
    worldScaleX : float
    worldScaleY : float
    vx : float
    vy : float
    width : float
    height : float
    hp : int
    alive : int
    custom0 : int64
    custom1 : int64
    custom2 : int64
    custom3 : int64
    aabbHalfX : float
    aabbHalfY : float
    active : int
    layerMask : uint
    hasWorldAabb : int
    aabbMinX : double
    aabbMinY : double
    aabbMaxX : double
    aabbMaxY : double
}

struct WorldSpawnCmd {
    uuidHigh : uint64
    uuidLow : uint64
    parentHigh : uint64
    parentLow : uint64
    kind : uint
    flags : uint
    x : float
    y : float
    rotation : float
    scaleX : float
    scaleY : float
    width : float
    height : float
    hp : int
}

struct WorldDestroyCmd {
    uuidHigh : uint64
    uuidLow : uint64
}

struct WorldParentCmd {
    childHigh : uint64
    childLow : uint64
    parentHigh : uint64
    parentLow : uint64
}

struct WorldTransformCmd {
    uuidHigh : uint64
    uuidLow : uint64
    x : float
    y : float
    rotation : float
    scaleX : float
    scaleY : float
}

struct WorldPropsCmd {
    uuidHigh : uint64
    uuidLow : uint64
    kind : uint
    flags : uint
    vx : float
    vy : float
    width : float
    height : float
    hp : int
    custom0 : int64
    custom1 : int64
    custom2 : int64
    custom3 : int64
    aabbHalfX : float
    aabbHalfY : float
    active : int
    layerMask : uint
    hasWorldAabb : int
    aabbMinX : double
    aabbMinY : double
    aabbMaxX : double
    aabbMaxY : double
}

struct WorldSpriteCmd {
    uuidHigh : uint64
    uuidLow : uint64
    textureAssetId : uint64
    atlasTileIndex : uint
    u0 : float
    v0 : float
    u1 : float
    v1 : float
    useExplicitUv : int
    colorRgba : uint
    shape : int
    blend : int
    sampler : int
    cornerRadius : float
    materialSlotId : uint
    zOrder : float
    sortLayer : int
    visible : int
}

struct WorldCameraCmd {
    x : float
    y : float
    zoom : float
    rotation : float
    setPosition : int
    setZoom : int
    setRotation : int
    snapImmediate : int
    feelKind : int // 0=StageCameraRequest, 1=AddTrauma, 2=SetWorldBounds, 3=SetPixelSnap, 4=ResetShake,
                   // 5=TriggerHitstop, 6=SetTimeScale, 7=TriggerHapticsPulse, 8=ConfigureShake, 9=ConfigureFollowDeadzone
    feelU32A : uint
    feelU32B : uint
}

struct WorldCameraShakeCmd {
    maxOffsetX : float
    maxOffsetY : float
    maxRotationRad : float
    traumaDecayPerSec : float
    frequencyHz : float
    reducedMotion : int
    traumaCurve : uint
}

struct WorldCameraFollowCmd {
    enabled : int
    dampingTauSec : float
    deadzoneHalfX : float
    deadzoneHalfY : float
    deadzoneSoftness : float
    lookaheadTime : float
    maxLookaheadDist : float
    lookaheadTauSec : float
    targetUuidHigh : uint64
    targetUuidLow : uint64
    teleportImmediate : int
}

struct WorldCameraSnapshot {
    valid : int
    cameraGeneration : uint64
    fixedX : float
    fixedY : float
    fixedZoom : float
    fixedRotation : float
    visualX : float
    visualY : float
    visualZoom : float
    shakeOffsetX : float
    shakeOffsetY : float
    shakeTrauma : float
    shakeIntensity : float
    followEnabled : int
    reducedMotion : int
    pixelSnap : int
    clampToBounds : int
}

struct WorldUiFeedbackSnapshot {
    activeThemeId : string
    themeGeneration : uint64
    activeToastCount : uint
    queuedToastCount : uint
    activeVirtualListCount : uint
    hasPendingThemeSwitch : int
    hasActiveConfirmDialog : int
    activeConfirmArmed : int
    lastConfirmHasResult : int
    lastConfirmOutcome : uint
    lastConfirmRequestTag : uint64
    lastConfirmWindowId : string
    lastConfirmGuardBlocked : int
}

struct WorldUiVirtualListSnapshot {
    listId : string
    totalItemCount : uint
    firstVisible : uint
    visibleCount : uint
    selectedItemIndex : int
    selectedItemKey : uint64
    scrollOffsetPx : float
    maxScrollOffsetPx : float
}

struct WorldVfxCmd {
    effectAssetId : uint64
    attachHigh : uint64
    attachLow : uint64
    x : float
    y : float
    dirX : float
    dirY : float
    burstCount : uint
    tintRgba : uint
    scale : float
}

struct WorldFieldWriteCmd {
    typeGuid : uint64
    fieldId : uint64
    kind : uint // 0=i64, 1=f64, 2=bool, 3=raw ScriptFieldKV from a restored snapshot
    i64Val : int64
    f64Val : double
    boolVal : int
}

struct WorldUiBindCmd {
    kind : uint // 0=i32, 1=f32, 2=bool, 3=text
    modelName : string
    fieldName : string
    i32Val : int
    f32Val : float
    boolVal : int
    textVal : string
}

struct WorldUiWindowCmd {
    kind : int // 0=Push, 1=Pop, 2=Close, 3=PopTo
    layerMode : int
    windowId : string
    rmlAsset : string
    styleAsset : string
    defaultFocusId : string
    backdropId : string
    handleBack : int
    closeOnBackdrop : int
}

struct WorldLifecycleCmd {
    kind : int // 1=LoadLevel, 2=Restart, 3=SetPaused
    targetLevelId : uint
    targetSceneName : string
    pauseState : int
}

struct WorldPresentationCmd {
    opcode : uint
    flags : uint
    targetLocalRef : uint
    secondaryLocalRef : uint
    auxLocalRef : uint
    assetGuid : uint64
    uuidHigh : uint64
    uuidLow : uint64
    keyA : uint64
    keyB : uint64
    valueBits : uint64
    u32A : uint
    u32B : uint
    u32C : uint
    i32A : int
    f0 : float
    f1 : float
    f2 : float
    f3 : float
    f4 : float
    auxKind : uint
}

struct WorldSpineAnimEvent {
    actorUuidHigh : uint64
    actorUuidLow : uint64
    advanceSeq : uint64
    playbackId : uint64
    trackIndex : uint
    eventKey : uint
    intValue : int
    floatValue : float
    eventTimeSec : float
}

struct Runtime2DWorldCtx {
    // Group 1: StepInfo + RNG + Keys + Actions + Pointers + UI Events
    worldKey : uint64
    simTick : uint64
    fixedDt : double
    levelId : uint
    scriptVersion : uint
    isResetPhase : int
    paused : int
    viewportWidth : uint
    viewportHeight : uint
    dpr : float
    programGeneration : uint64
    protocolDigest : string

    rngState : uint64
    rngInc : uint64
    rngStepsConsumed : uint

    keyBits : uint64[8] // Covers W3C physical keycodes 0..511

    actions : WorldActionState[64]
    actionCount : uint

    pointers : WorldPointerState[16]
    pointerCount : uint

    uiEvents : WorldUiActionEvent[32]
    uiEventCount : uint

    // Group 2: Entity snapshots (step-start, up to 1024 entities)
    entities : WorldEntitySnapshot[1024]
    entityCount : uint
    entityCapacity : uint

    // Group 4: Persistent field mirror (for read-after-write) + Locale
    scriptTypeGuid : uint64
    fieldIds : uint64[16]
    fieldKinds : uint[16] // 0=i64, 1=f64, 2=bool, 3=raw ScriptFieldKV from a restored snapshot
    fieldI64 : int64[16]
    fieldF64 : double[16]
    fieldBool : int[16]
    fieldCount : uint

    activeLocaleTag : string
    locKeys : string[256]
    locValues : string[256]
    locCount : uint

    // Ordered command log replayed verbatim into IScriptWorldContext on host return
    opKinds : uint[2048]
    opIndices : uint[2048]
    opCount : uint
    cmdOverflow : int
    hasPendingLifecycle : int
    errorLatched : int
    faultCode : uint // Legacy mirror: 0=Ok, 1=InvalidArgument, 2=OutOfRange, 3=NotFound, 4=InvalidState, 5=IncompatibleContent, 6=OutOfCapacity
    faultMessage : string

    // P21 First-Error Latch (immutable once latched; tail overflow cannot overwrite earlier errors)
    firstErrorOpIndex : uint
    firstErrorOpCode : uint
    firstErrorCode : uint // ContractError 0..28
    firstErrorStage : uint // ErrorStage 0..14
    firstErrorRequired : uint
    firstErrorAvailable : uint
    firstErrorFieldId : uint64
    createdLocalRefCount : uint
    sceneOpCount : uint
    uiOpCount : uint
    vfxOpCount : uint

    // P21 Presentation Receipt Snapshot & Ack Log (capacity 64 matches LivePresentationBundle::kMaxReceiptEntries)
    receiptIds : uint64[64]
    receiptStatuses : int[64]
    receiptErrorCodes : uint[64]
    receiptResultHandles : uint64[64]
    receiptHandleKinds : uint[64]
    receiptHandleGens : uint[64]
    receiptPlayGens : uint[64]
    receiptCount : uint
    receiptAcks : uint64[64]
    receiptAckCount : uint

    spawns : WorldSpawnCmd[512]
    spawnCount : uint

    destroys : WorldDestroyCmd[512]
    destroyCount : uint

    parents : WorldParentCmd[256]
    parentCount : uint

    transforms : WorldTransformCmd[1024]
    transformCount : uint

    props : WorldPropsCmd[512]
    propCount : uint

    sprites : WorldSpriteCmd[512]
    spriteCount : uint

    cameras : WorldCameraCmd[64]
    cameraCount : uint

    vfxEvents : WorldVfxCmd[64]
    vfxCount : uint

    fieldWrites : WorldFieldWriteCmd[1024]
    fieldWriteCount : uint

    uiBinds : WorldUiBindCmd[256]
    uiBindCount : uint

    uiWindows : WorldUiWindowCmd[32]
    uiWindowCount : uint

    localeSwitches : string[8]
    localeSwitchCount : uint

    lifecycleCmds : WorldLifecycleCmd[8]
    lifecycleCmdCount : uint

    presCmds : WorldPresentationCmd[256]
    presCmdCount : uint

    // Wave 12: Input buffer & combo match snapshot + consumed buffer replay log (lossless 64-bit IDs)
    bufferedActionIds : uint64[64]
    bufferedActionCount : uint
    consumedBufferedIds : uint64[64]
    consumedBufferedCount : uint
    comboMatchIds : uint64[16]
    comboMatchCount : uint

    // CORE-05: Full 128-bit nearest-entity query result cache (cleared on entry & before each query)
    nearestHit : int
    nearestWorldKey : uint64
    nearestUuidHigh : uint64
    nearestUuidLow : uint64
    nearestEntityIndex : int
    nearestDistSq : float

    // CORE-08: Frame Spine animation event snapshot
    spineEvents : WorldSpineAnimEvent[64]
    spineEventCount : uint

    // CORE-27: Camera2D config commands + published snapshot + read-only UI feedback snapshot
    cameraShakeCmds : WorldCameraShakeCmd[16]
    cameraShakeCmdCount : uint
    cameraFollowCmds : WorldCameraFollowCmd[16]
    cameraFollowCmdCount : uint
    cameraSnapshot : WorldCameraSnapshot
    uiFeedback : WorldUiFeedbackSnapshot
    uiVirtualLists : WorldUiVirtualListSnapshot[16]
    uiVirtualListCount : uint
}

def private is_finite_f32(v : float) : bool {
    return (v - v) == 0.0f
}

def private is_finite_f64(v : double) : bool {
    return (v - v) == 0.0lf
}

def private is_valid_scale2d(sx : float; sy : float) : bool {
    return is_finite_f32(sx) && is_finite_f32(sy) && sx != 0.0f && sy != 0.0f
}

def private is_pos_finite(v : float) : bool {
    return is_finite_f32(v) && v > 0.0f
}

def private is_nonneg_finite(v : float) : bool {
    return is_finite_f32(v) && v >= 0.0f
}

def private contract_err_to_legacy_fault(contractErr : uint) : uint {
    if (contractErr == 1u) { return 1u } // InvalidArgument
    if (contractErr == 2u) { return 3u } // NotFound
    if (contractErr == 4u) { return 6u } // OutOfCapacity
    if (contractErr == 8u) { return 4u } // InvalidState
    if (contractErr == 18u) { return 5u } // IncompatibleContent
    return 4u
}

def private latch_first_error(var world : Runtime2DWorldCtx; contractErr : uint; stage : uint;
                              opIndex : uint; opCode : uint; fieldId : uint64;
                              reqCap : uint; availCap : uint; msg : string) {
    if (world.errorLatched == 0) {
        world.errorLatched = 1
        world.faultCode = contract_err_to_legacy_fault(contractErr)
        world.faultMessage = msg
        world.firstErrorOpIndex = opIndex
        world.firstErrorOpCode = opCode
        world.firstErrorCode = contractErr
        world.firstErrorStage = stage
        world.firstErrorRequired = reqCap
        world.firstErrorAvailable = availCap
        world.firstErrorFieldId = fieldId
    }
}

def private latch_world_fault(var world : Runtime2DWorldCtx; code : uint; msg : string) {
    if (world.errorLatched == 0) {
        var contractErr = 8u
        if (code == 1u || code == 2u) { contractErr = 1u }
        elif (code == 3u) { contractErr = 2u }
        elif (code == 4u) { contractErr = 8u }
        elif (code == 5u) { contractErr = 18u }
        elif (code == 6u) { contractErr = 4u }
        world.errorLatched = 1
        world.faultCode = code
        world.faultMessage = msg
        world.firstErrorOpIndex = world.opCount + 1u
        world.firstErrorOpCode = 0u
        world.firstErrorCode = contractErr
        world.firstErrorStage = 5u
        world.firstErrorRequired = 0u
        world.firstErrorAvailable = 0u
        world.firstErrorFieldId = 0ul
    }
}

def private unified_op_budget_domain(opKind : uint) : uint {
    // 1 = Scene (cap 1024), 2 = Ui (cap 256), 3 = Vfx (cap 64), 0 = Other
    if ((opKind >= 1u && opKind <= 6u) || (opKind >= 16u && opKind <= 25u) ||
        (opKind >= 28u && opKind <= 31u) || (opKind >= 36u && opKind <= 41u) ||
        (opKind >= 46u && opKind <= 48u) || opKind == 62u) {
        return 1u
    }
    if ((opKind >= 10u && opKind <= 12u) || (opKind >= 56u && opKind <= 58u)) {
        return 2u
    }
    if (opKind == 8u || opKind == 26u || opKind == 27u || (opKind >= 59u && opKind <= 61u)) {
        return 3u
    }
    return 0u
}

def private preflight_op_budget(var world : Runtime2DWorldCtx; opKind : uint) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.cmdOverflow != 0 || world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, opKind, uint64(opKind), 2049u, 2048u,
                          "total op capacity exceeded")
        return false
    }
    let dom = unified_op_budget_domain(opKind)
    if (dom == 1u && world.sceneOpCount >= 1024u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, opKind, uint64(opKind), 1025u, 1024u,
                          "scene op capacity exceeded")
        return false
    }
    if (dom == 2u && world.uiOpCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, opKind, uint64(opKind), 257u, 256u,
                          "ui op capacity exceeded")
        return false
    }
    if (dom == 3u && world.vfxOpCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, opKind, uint64(opKind), 65u, 64u,
                          "vfx op capacity exceeded")
        return false
    }
    if (opKind >= 16u && world.presCmdCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, opKind, uint64(opKind), 257u, 256u,
                          "presentation op capacity exceeded")
        return false
    }
    return true
}

def private record_world_op(var world : Runtime2DWorldCtx; opKind : uint; payloadIdx : uint) : bool {
    if (!preflight_op_budget(world, opKind)) {
        return false
    }
    let idx = int(world.opCount)
    world.opKinds[idx] = opKind
    world.opIndices[idx] = payloadIdx
    world.opCount = world.opCount + 1u
    let dom = unified_op_budget_domain(opKind)
    if (dom == 1u) {
        world.sceneOpCount = world.sceneOpCount + 1u
    } elif (dom == 2u) {
        world.uiOpCount = world.uiOpCount + 1u
    } elif (dom == 3u) {
        world.vfxOpCount = world.vfxOpCount + 1u
    }
    return true
}

// --- Group 1: StepInfo, Input, Pointers, UI Events, RNG ---

def public world_key(world : Runtime2DWorldCtx) : uint64 { return world.worldKey }
def public world_sim_tick(world : Runtime2DWorldCtx) : uint64 { return world.simTick }
def public world_fixed_dt(world : Runtime2DWorldCtx) : double { return world.fixedDt }
def public world_level_id(world : Runtime2DWorldCtx) : uint { return world.levelId }
def public world_script_version(world : Runtime2DWorldCtx) : uint { return world.scriptVersion }
def public world_is_reset_phase(world : Runtime2DWorldCtx) : bool { return world.isResetPhase != 0 }
def public world_is_paused(world : Runtime2DWorldCtx) : bool { return world.paused != 0 }
def public world_viewport_width(world : Runtime2DWorldCtx) : uint { return world.viewportWidth }
def public world_viewport_height(world : Runtime2DWorldCtx) : uint { return world.viewportHeight }
def public world_dpr(world : Runtime2DWorldCtx) : float { return world.dpr }

def private find_action_slot(world : Runtime2DWorldCtx; actionId : uint64) : int {
    let n = world.actionCount < 64u ? int(world.actionCount) : 64
    for (i in range(n)) {
        if (world.actions[i].actionId == actionId) {
            return i
        }
    }
    return -1
}

def private require_action_slot(var world : Runtime2DWorldCtx; actionId : uint64) : int {
    let idx = find_action_slot(world, actionId)
    if (idx < 0) {
        latch_world_fault(world, 3u, "undeclared actionId")
    }
    return idx
}

def public read_action_x(var world : Runtime2DWorldCtx; actionId : uint64) : float {
    let idx = require_action_slot(world, actionId)
    return idx >= 0 ? world.actions[idx].x : 0.0f
}
def public read_action_y(var world : Runtime2DWorldCtx; actionId : uint64) : float {
    let idx = require_action_slot(world, actionId)
    return idx >= 0 ? world.actions[idx].y : 0.0f
}
def public read_action_held(var world : Runtime2DWorldCtx; actionId : uint64) : bool {
    let idx = require_action_slot(world, actionId)
    return idx >= 0 && world.actions[idx].held != 0
}
def public read_action_just_pressed(var world : Runtime2DWorldCtx; actionId : uint64) : bool {
    let idx = require_action_slot(world, actionId)
    return idx >= 0 && world.actions[idx].justPressed != 0
}
def public read_action_just_released(var world : Runtime2DWorldCtx; actionId : uint64) : bool {
    let idx = require_action_slot(world, actionId)
    return idx >= 0 && world.actions[idx].justReleased != 0
}
def public read_action_buffered(var world : Runtime2DWorldCtx; actionId : uint64) : bool {
    let idx = require_action_slot(world, actionId)
    return idx >= 0 && world.actions[idx].buffered != 0
}

def private check_action_index(var world : Runtime2DWorldCtx; index : uint) : bool {
    if (index < world.actionCount && index < 64u) {
        return true
    }
    latch_world_fault(world, 2u, "action index out of range")
    return false
}

def public input_declared_action_count(world : Runtime2DWorldCtx) : uint {
    return world.actionCount < 64u ? world.actionCount : 64u
}
def public input_read_action_at_id(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_action_index(world, index) ? world.actions[int(index)].actionId : 0ul
}
def public input_read_action_at_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_action_index(world, index) ? world.actions[int(index)].x : 0.0f
}
def public input_read_action_at_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_action_index(world, index) ? world.actions[int(index)].y : 0.0f
}
def public input_read_action_at_held(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_action_index(world, index) && world.actions[int(index)].held != 0
}
def public input_read_action_at_just_pressed(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_action_index(world, index) && world.actions[int(index)].justPressed != 0
}
def public input_read_action_at_just_released(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_action_index(world, index) && world.actions[int(index)].justReleased != 0
}
def public input_read_action_at_buffered(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_action_index(world, index) && world.actions[int(index)].buffered != 0
}

def public is_key_held(var world : Runtime2DWorldCtx; keyCode : uint) : bool {
    if (keyCode >= 512u) {
        return false
    }
    let word = int(keyCode >> 6u)
    let bit = uint64(keyCode & 63u)
    return (world.keyBits[word] & (1ul << bit)) != 0ul
}

def private check_pointer_index(var world : Runtime2DWorldCtx; index : uint) : bool {
    if (index < world.pointerCount && index < 16u) {
        return true
    }
    latch_world_fault(world, 2u, "pointer index out of range")
    return false
}

def public active_pointer_count(world : Runtime2DWorldCtx) : uint { return world.pointerCount }
def public pointer_id(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_pointer_index(world, index) ? world.pointers[int(index)].pointerId : 0ul
}
def public pointer_logical_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_pointer_index(world, index) ? world.pointers[int(index)].logicalX : 0.0f
}
def public pointer_logical_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_pointer_index(world, index) ? world.pointers[int(index)].logicalY : 0.0f
}
def public pointer_world_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_pointer_index(world, index) ? world.pointers[int(index)].worldX : 0.0f
}
def public pointer_world_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_pointer_index(world, index) ? world.pointers[int(index)].worldY : 0.0f
}
def public pointer_wheel_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_pointer_index(world, index) ? world.pointers[int(index)].wheelDeltaX : 0.0f
}
def public pointer_wheel_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_pointer_index(world, index) ? world.pointers[int(index)].wheelDeltaY : 0.0f
}
def public pointer_primary_down(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].primaryDown != 0
}
def public pointer_primary_just_pressed(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].primaryJustPressed != 0
}
def public pointer_secondary_down(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].secondaryDown != 0
}
def public pointer_secondary_just_pressed(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].secondaryJustPressed != 0
}
def public pointer_middle_down(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].middleDown != 0
}
def public pointer_hovered(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].hovered != 0
}
def public pointer_is_touch(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].isTouch != 0
}
def public pointer_active(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_pointer_index(world, index) && world.pointers[int(index)].active != 0
}

def private check_ui_event_index(var world : Runtime2DWorldCtx; index : uint) : bool {
    if (index < world.uiEventCount && index < 32u) {
        return true
    }
    latch_world_fault(world, 2u, "ui action event index out of range")
    return false
}

def public ui_action_event_count(world : Runtime2DWorldCtx) : uint { return world.uiEventCount }
def public ui_action_event_sequence(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_ui_event_index(world, index) ? world.uiEvents[int(index)].sequence : 0ul
}
def public ui_action_event_id(var world : Runtime2DWorldCtx; index : uint) : uint {
    return check_ui_event_index(world, index) ? world.uiEvents[int(index)].actionId : 0u
}
def public ui_action_event_window(var world : Runtime2DWorldCtx; index : uint) : string {
    return check_ui_event_index(world, index) ? world.uiEvents[int(index)].windowId : ""
}
def public ui_action_event_name(var world : Runtime2DWorldCtx; index : uint) : string {
    return check_ui_event_index(world, index) ? world.uiEvents[int(index)].actionName : ""
}
def public ui_action_event_source(var world : Runtime2DWorldCtx; index : uint) : string {
    return check_ui_event_index(world, index) ? world.uiEvents[int(index)].sourceId : ""
}
def public ui_action_event_arg(var world : Runtime2DWorldCtx; index : uint) : string {
    return check_ui_event_index(world, index) ? world.uiEvents[int(index)].argUtf8 : ""
}

// Bit-exact nova::Pcg32 step (engine/foundation/math/pcg32.hpp).
def public next_random_u32(var world : Runtime2DWorldCtx) : uint {
    let oldState = world.rngState
    world.rngState = world.rngState * 6364136223846793005ul + world.rngInc
    world.rngStepsConsumed = world.rngStepsConsumed + 1u
    let xorshifted = uint(((oldState >> 18ul) ^ oldState) >> 27ul)
    let rot = uint(oldState >> 59ul)
    return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u))
}

def public next_random_float01(var world : Runtime2DWorldCtx) : float {
    let bits = next_random_u32(world) >> 8u
    return float(bits) * (1.0f / 16777216.0f)
}

def public current_rng_state(world : Runtime2DWorldCtx) : uint64 { return world.rngState }

// --- Group 2: Scene & Entities ---

def public entity_count(world : Runtime2DWorldCtx) : uint { return world.entityCount }
def public entity_capacity(world : Runtime2DWorldCtx) : uint { return world.entityCapacity }

def public find_entity_index_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64) : int {
    if (uuidHi == 0ul && uuidLo == 0ul) {
        latch_world_fault(world, 1u, "zero entity uuid")
        return -1
    }
    let n = world.entityCount < 1024u ? int(world.entityCount) : 1024
    for (i in range(n)) {
        if (world.entities[i].uuidHigh == uuidHi && world.entities[i].uuidLow == uuidLo) {
            return i
        }
    }
    return -1
}

def private check_entity_index(var world : Runtime2DWorldCtx; index : uint) : bool {
    if (index < world.entityCount && index < 1024u) {
        return true
    }
    latch_world_fault(world, 2u, "entity index out of range")
    return false
}

def public entity_uuid_hi(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_entity_index(world, index) ? world.entities[int(index)].uuidHigh : 0ul
}
def public entity_uuid_lo(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_entity_index(world, index) ? world.entities[int(index)].uuidLow : 0ul
}
def public entity_parent_uuid_hi(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_entity_index(world, index) ? world.entities[int(index)].parentUuidHigh : 0ul
}
def public entity_parent_uuid_lo(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_entity_index(world, index) ? world.entities[int(index)].parentUuidLow : 0ul
}
def public entity_kind(var world : Runtime2DWorldCtx; index : uint) : uint {
    return check_entity_index(world, index) ? world.entities[int(index)].kind : 0u
}
def public entity_flags(var world : Runtime2DWorldCtx; index : uint) : uint {
    return check_entity_index(world, index) ? world.entities[int(index)].flags : 0u
}
def public entity_local_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].localX : 0.0f
}
def public entity_local_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].localY : 0.0f
}
def public entity_local_rotation(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].localRotation : 0.0f
}
def public entity_local_scale_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].localScaleX : 1.0f
}
def public entity_local_scale_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].localScaleY : 1.0f
}
def public entity_world_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].worldX : 0.0f
}
def public entity_world_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].worldY : 0.0f
}
def public entity_world_rotation(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].worldRotation : 0.0f
}
def public entity_world_scale_x(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].worldScaleX : 1.0f
}
def public entity_world_scale_y(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].worldScaleY : 1.0f
}
def public entity_vx(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].vx : 0.0f
}
def public entity_vy(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].vy : 0.0f
}
def public entity_width(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].width : 0.0f
}
def public entity_height(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_entity_index(world, index) ? world.entities[int(index)].height : 0.0f
}
def public entity_hp(var world : Runtime2DWorldCtx; index : uint) : int {
    return check_entity_index(world, index) ? world.entities[int(index)].hp : 0
}
def public entity_custom(var world : Runtime2DWorldCtx; index : uint; slot : uint) : int64 {
    if (!check_entity_index(world, index)) {
        return 0l
    }
    let idx = int(index)
    if (slot == 0u) { return world.entities[idx].custom0 }
    if (slot == 1u) { return world.entities[idx].custom1 }
    if (slot == 2u) { return world.entities[idx].custom2 }
    if (slot == 3u) { return world.entities[idx].custom3 }
    latch_world_fault(world, 2u, "entity custom slot out of range")
    return 0l
}
def public entity_alive(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_entity_index(world, index) && world.entities[int(index)].alive != 0
}
def public entity_active(var world : Runtime2DWorldCtx; index : uint) : bool {
    return check_entity_index(world, index) && world.entities[int(index)].active != 0
}
def public entity_layer_mask(var world : Runtime2DWorldCtx; index : uint) : uint {
    return check_entity_index(world, index) ? world.entities[int(index)].layerMask : 0u
}

def public queue_spawn_entity(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                              parentHi : uint64; parentLo : uint64; kind : uint; flags : uint;
                              x : float; y : float; rotRad : float; scaleX : float; scaleY : float;
                              width : float; height : float; hp : int) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((uuidHi == 0ul && uuidLo == 0ul) || !is_valid_scale2d(scaleX, scaleY) || !is_finite_f32(x) ||
        !is_finite_f32(y) || !is_finite_f32(rotRad) || !is_nonneg_finite(width) || !is_nonneg_finite(height)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 1u, 1ul, 0u, 0u, "invalid spawn desc")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 1u, 1ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.spawnCount >= 512u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 1u, 1ul, 513u, 512u, "spawn command capacity exceeded")
        return false
    }
    let idx = world.spawnCount
    let i = int(idx)
    world.spawns[i].uuidHigh = uuidHi
    world.spawns[i].uuidLow = uuidLo
    world.spawns[i].parentHigh = parentHi
    world.spawns[i].parentLow = parentLo
    world.spawns[i].kind = kind
    world.spawns[i].flags = flags
    world.spawns[i].x = x
    world.spawns[i].y = y
    world.spawns[i].rotation = rotRad
    world.spawns[i].scaleX = scaleX
    world.spawns[i].scaleY = scaleY
    world.spawns[i].width = width
    world.spawns[i].height = height
    world.spawns[i].hp = hp
    world.spawnCount = idx + 1u
    return record_world_op(world, 1u, idx)
}

def public queue_destroy_entity_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (uuidHi == 0ul && uuidLo == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 2u, 2ul, 0u, 0u, "zero uuid in destroy")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 2u, 2ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.destroyCount >= 512u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 2u, 2ul, 513u, 512u, "destroy command capacity exceeded")
        return false
    }
    let idx = world.destroyCount
    let i = int(idx)
    world.destroys[i].uuidHigh = uuidHi
    world.destroys[i].uuidLow = uuidLo
    world.destroyCount = idx + 1u
    return record_world_op(world, 2u, idx)
}

def public queue_set_parent_by_uuid(var world : Runtime2DWorldCtx; childHi : uint64; childLo : uint64;
                                    parentHi : uint64; parentLo : uint64) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((childHi == 0ul && childLo == 0ul) || (childHi == parentHi && childLo == parentLo)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 3u, 3ul, 0u, 0u, "invalid parent/child uuid")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 3u, 3ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.parentCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 3u, 3ul, 257u, 256u, "parent command capacity exceeded")
        return false
    }
    let idx = world.parentCount
    let i = int(idx)
    world.parents[i].childHigh = childHi
    world.parents[i].childLow = childLo
    world.parents[i].parentHigh = parentHi
    world.parents[i].parentLow = parentLo
    world.parentCount = idx + 1u
    return record_world_op(world, 3u, idx)
}

def public queue_set_local_transform_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                             x : float; y : float; rotRad : float; scaleX : float; scaleY : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((uuidHi == 0ul && uuidLo == 0ul) || !is_finite_f32(x) || !is_finite_f32(y) ||
        !is_finite_f32(rotRad) || !is_valid_scale2d(scaleX, scaleY)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 4u, 4ul, 0u, 0u, "invalid local transform")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 4u, 4ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.transformCount >= 1024u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 4u, 4ul, 1025u, 1024u, "transform command capacity exceeded")
        return false
    }
    let idx = world.transformCount
    let i = int(idx)
    world.transforms[i].uuidHigh = uuidHi
    world.transforms[i].uuidLow = uuidLo
    world.transforms[i].x = x
    world.transforms[i].y = y
    world.transforms[i].rotation = rotRad
    world.transforms[i].scaleX = scaleX
    world.transforms[i].scaleY = scaleY
    world.transformCount = idx + 1u
    return record_world_op(world, 4u, idx)
}

def public queue_set_entity_props_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                          kind : uint; flags : uint; vx : float; vy : float;
                                          width : float; height : float; hp : int;
                                          c0 : int64; c1 : int64; c2 : int64; c3 : int64) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((uuidHi == 0ul && uuidLo == 0ul) || !is_finite_f32(vx) || !is_finite_f32(vy) ||
        !is_nonneg_finite(width) || !is_nonneg_finite(height)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 5u, 5ul, 0u, 0u, "invalid entity props")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 5u, 5ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.propCount >= 512u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 5u, 5ul, 513u, 512u, "props command capacity exceeded")
        return false
    }
    let idx = world.propCount
    let i = int(idx)
    world.props[i].uuidHigh = uuidHi
    world.props[i].uuidLow = uuidLo
    world.props[i].kind = kind
    world.props[i].flags = flags
    world.props[i].vx = vx
    world.props[i].vy = vy
    world.props[i].width = width
    world.props[i].height = height
    world.props[i].hp = hp
    world.props[i].custom0 = c0
    world.props[i].custom1 = c1
    world.props[i].custom2 = c2
    world.props[i].custom3 = c3
    world.propCount = idx + 1u
    return record_world_op(world, 5u, idx)
}

// --- Group 3: Presentation & Feedback ---

def public stage_sprite_visual_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                       textureAssetId : uint64; atlasTileIndex : uint; colorRgba : uint;
                                       shape : int; blend : int; sampler : int; cornerRadius : float;
                                       materialSlotId : uint; zOrder : float; sortLayer : int; visible : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((uuidHi == 0ul && uuidLo == 0ul) || shape < 0 || shape > 1 || blend < 0 || blend > 4 ||
        sampler < 0 || sampler > 1 || !is_nonneg_finite(cornerRadius) || !is_finite_f32(zOrder)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 6u, 6ul, 0u, 0u, "invalid sprite visual")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 6u, 6ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.spriteCount >= 512u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 6u, 6ul, 513u, 512u, "sprite command capacity exceeded")
        return false
    }
    let idx = world.spriteCount
    let i = int(idx)
    world.sprites[i].uuidHigh = uuidHi
    world.sprites[i].uuidLow = uuidLo
    world.sprites[i].textureAssetId = textureAssetId
    world.sprites[i].atlasTileIndex = atlasTileIndex
    world.sprites[i].u0 = 0.0f
    world.sprites[i].v0 = 0.0f
    world.sprites[i].u1 = 1.0f
    world.sprites[i].v1 = 1.0f
    world.sprites[i].useExplicitUv = 0
    world.sprites[i].colorRgba = colorRgba
    world.sprites[i].shape = shape
    world.sprites[i].blend = blend
    world.sprites[i].sampler = sampler
    world.sprites[i].cornerRadius = cornerRadius
    world.sprites[i].materialSlotId = materialSlotId
    world.sprites[i].zOrder = zOrder
    world.sprites[i].sortLayer = sortLayer
    world.sprites[i].visible = visible ? 1 : 0
    world.spriteCount = idx + 1u
    return record_world_op(world, 6u, idx)
}

def public stage_sprite_uv_visual_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                          textureAssetId : uint64; u0 : float; v0 : float; u1 : float; v1 : float;
                                          colorRgba : uint; shape : int; blend : int; sampler : int;
                                          cornerRadius : float; materialSlotId : uint; zOrder : float;
                                          sortLayer : int; visible : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((uuidHi == 0ul && uuidLo == 0ul) || shape < 0 || shape > 1 || blend < 0 || blend > 4 ||
        sampler < 0 || sampler > 1 || !is_finite_f32(u0) || !is_finite_f32(v0) || !is_finite_f32(u1) ||
        !is_finite_f32(v1) || !is_nonneg_finite(cornerRadius) || !is_finite_f32(zOrder)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 6u, 6ul, 0u, 0u, "invalid sprite uv visual")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 6u, 6ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.spriteCount >= 512u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 6u, 6ul, 513u, 512u, "sprite command capacity exceeded")
        return false
    }
    let idx = world.spriteCount
    let i = int(idx)
    world.sprites[i].uuidHigh = uuidHi
    world.sprites[i].uuidLow = uuidLo
    world.sprites[i].textureAssetId = textureAssetId
    world.sprites[i].atlasTileIndex = 0u
    world.sprites[i].u0 = u0
    world.sprites[i].v0 = v0
    world.sprites[i].u1 = u1
    world.sprites[i].v1 = v1
    world.sprites[i].useExplicitUv = 1
    world.sprites[i].colorRgba = colorRgba
    world.sprites[i].shape = shape
    world.sprites[i].blend = blend
    world.sprites[i].sampler = sampler
    world.sprites[i].cornerRadius = cornerRadius
    world.sprites[i].materialSlotId = materialSlotId
    world.sprites[i].zOrder = zOrder
    world.sprites[i].sortLayer = sortLayer
    world.sprites[i].visible = visible ? 1 : 0
    world.spriteCount = idx + 1u
    return record_world_op(world, 6u, idx)
}

def public stage_camera_request(var world : Runtime2DWorldCtx; x : float; y : float; zoom : float; rotRad : float;
                                setPos : bool; setZoom : bool; setRot : bool; snapImmediate : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if ((setPos && (!is_finite_f32(x) || !is_finite_f32(y))) || (setZoom && !is_pos_finite(zoom)) ||
        (setRot && !is_finite_f32(rotRad))) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 7ul, 0u, 0u, "invalid camera request")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = x
    world.cameras[i].y = y
    world.cameras[i].zoom = zoom
    world.cameras[i].rotation = rotRad
    world.cameras[i].setPosition = setPos ? 1 : 0
    world.cameras[i].setZoom = setZoom ? 1 : 0
    world.cameras[i].setRotation = setRot ? 1 : 0
    world.cameras[i].snapImmediate = snapImmediate ? 1 : 0
    world.cameras[i].feelKind = 0
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public stage_vfx_event(var world : Runtime2DWorldCtx; effectAssetId : uint64; attachHi : uint64; attachLo : uint64;
                           x : float; y : float; dirX : float; dirY : float; burstCount : uint;
                           tintRgba : uint; scale : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_finite_f32(x) || !is_finite_f32(y) || !is_finite_f32(dirX) || !is_finite_f32(dirY) ||
        !is_pos_finite(scale)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 8u, 8ul, 0u, 0u, "invalid vfx event")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 8u, 8ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.vfxCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 8u, 8ul, 65u, 64u, "vfx event capacity exceeded")
        return false
    }
    let idx = world.vfxCount
    let i = int(idx)
    world.vfxEvents[i].effectAssetId = effectAssetId
    world.vfxEvents[i].attachHigh = attachHi
    world.vfxEvents[i].attachLow = attachLo
    world.vfxEvents[i].x = x
    world.vfxEvents[i].y = y
    world.vfxEvents[i].dirX = dirX
    world.vfxEvents[i].dirY = dirY
    world.vfxEvents[i].burstCount = burstCount
    world.vfxEvents[i].tintRgba = tintRgba
    world.vfxEvents[i].scale = scale
    world.vfxCount = idx + 1u
    return record_world_op(world, 8u, idx)
}

// --- Group 4: Persistent Instance Fields & UI / Locale ---

def public script_type_guid(world : Runtime2DWorldCtx) : uint64 { return world.scriptTypeGuid }

def private find_world_field(world : Runtime2DWorldCtx; fieldId : uint64) : int {
    let n = world.fieldCount < 16u ? int(world.fieldCount) : 16
    for (i in range(n)) {
        if (world.fieldIds[i] == fieldId) {
            return i
        }
    }
    return -1
}

def public read_field_i64(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; fallbackValue : int64) : int64 {
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_world_fault(world, 5u, "script field typeGuid mismatch")
        return fallbackValue
    }
    let idx = find_world_field(world, stableFieldId)
    if (idx < 0) {
        return fallbackValue
    }
    if (world.fieldKinds[idx] != 3u && world.fieldKinds[idx] != 0u) {
        latch_world_fault(world, 5u, "script field type mismatch")
        return fallbackValue
    }
    return world.fieldI64[idx]
}

def public read_field_f64(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; fallbackValue : double) : double {
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_world_fault(world, 5u, "script field typeGuid mismatch")
        return fallbackValue
    }
    let idx = find_world_field(world, stableFieldId)
    if (idx < 0) {
        return fallbackValue
    }
    if (world.fieldKinds[idx] != 3u && world.fieldKinds[idx] != 1u) {
        latch_world_fault(world, 5u, "script field type mismatch")
        return fallbackValue
    }
    return world.fieldF64[idx]
}

def public read_field_bool(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; fallbackValue : bool) : bool {
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_world_fault(world, 5u, "script field typeGuid mismatch")
        return fallbackValue
    }
    let idx = find_world_field(world, stableFieldId)
    if (idx < 0) {
        return fallbackValue
    }
    if (world.fieldKinds[idx] != 3u && world.fieldKinds[idx] != 2u) {
        latch_world_fault(world, 5u, "script field type mismatch")
        return fallbackValue
    }
    return world.fieldBool[idx] != 0
}

def private mirror_world_field_write(var world : Runtime2DWorldCtx; fieldId : uint64; kind : uint;
                                     i64Val : int64; f64Val : double; boolVal : int) : bool {
    let existing = find_world_field(world, fieldId)
    if (existing >= 0) {
        world.fieldKinds[existing] = kind
        world.fieldI64[existing] = i64Val
        world.fieldF64[existing] = f64Val
        world.fieldBool[existing] = boolVal
        return true
    }
    if (world.fieldCount < 16u) {
        let idx = int(world.fieldCount)
        world.fieldIds[idx] = fieldId
        world.fieldKinds[idx] = kind
        world.fieldI64[idx] = i64Val
        world.fieldF64[idx] = f64Val
        world.fieldBool[idx] = boolVal
        world.fieldCount = world.fieldCount + 1u
        return true
    }
    return false
}

def public write_field_i64(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; value : int64) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_first_error(world, 18u, 5u, world.opCount + 1u, 9u, stableFieldId, 0u, 0u, "script field typeGuid mismatch")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.fieldWriteCount >= 1024u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 1025u, 1024u, "NanoAOT field write capacity exceeded")
        return false
    }
    if (!mirror_world_field_write(world, stableFieldId, 0u, value, 0.0lf, 0)) {
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 17u, 16u, "script field capacity exceeded")
        return false
    }
    let idx = world.fieldWriteCount
    let i = int(idx)
    world.fieldWrites[i].typeGuid = typeGuid
    world.fieldWrites[i].fieldId = stableFieldId
    world.fieldWrites[i].kind = 0u
    world.fieldWrites[i].i64Val = value
    world.fieldWrites[i].f64Val = 0.0lf
    world.fieldWrites[i].boolVal = 0
    world.fieldWriteCount = idx + 1u
    return record_world_op(world, 9u, idx)
}

def public write_field_f64(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; value : double) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_first_error(world, 18u, 5u, world.opCount + 1u, 9u, stableFieldId, 0u, 0u, "script field typeGuid mismatch")
        return false
    }
    if (!is_finite_f64(value)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 9u, stableFieldId, 0u, 0u, "non-finite f64 field value")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.fieldWriteCount >= 1024u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 1025u, 1024u, "NanoAOT field write capacity exceeded")
        return false
    }
    if (!mirror_world_field_write(world, stableFieldId, 1u, 0l, value, 0)) {
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 17u, 16u, "script field capacity exceeded")
        return false
    }
    let idx = world.fieldWriteCount
    let i = int(idx)
    world.fieldWrites[i].typeGuid = typeGuid
    world.fieldWrites[i].fieldId = stableFieldId
    world.fieldWrites[i].kind = 1u
    world.fieldWrites[i].i64Val = 0l
    world.fieldWrites[i].f64Val = value
    world.fieldWrites[i].boolVal = 0
    world.fieldWriteCount = idx + 1u
    return record_world_op(world, 9u, idx)
}

def public write_field_bool(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; value : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_first_error(world, 18u, 5u, world.opCount + 1u, 9u, stableFieldId, 0u, 0u, "script field typeGuid mismatch")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.fieldWriteCount >= 1024u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 1025u, 1024u, "NanoAOT field write capacity exceeded")
        return false
    }
    let bv = value ? 1 : 0
    if (!mirror_world_field_write(world, stableFieldId, 2u, 0l, 0.0lf, bv)) {
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 9u, stableFieldId, 17u, 16u, "script field capacity exceeded")
        return false
    }
    let idx = world.fieldWriteCount
    let i = int(idx)
    world.fieldWrites[i].typeGuid = typeGuid
    world.fieldWrites[i].fieldId = stableFieldId
    world.fieldWrites[i].kind = 2u
    world.fieldWrites[i].i64Val = 0l
    world.fieldWrites[i].f64Val = 0.0lf
    world.fieldWrites[i].boolVal = bv
    world.fieldWriteCount = idx + 1u
    return record_world_op(world, 9u, idx)
}

def public stage_ui_bind_i32(var world : Runtime2DWorldCtx; modelName : string; fieldName : string; value : int) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiBindCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 257u, 256u, "ui bind capacity exceeded")
        return false
    }
    let idx = world.uiBindCount
    let i = int(idx)
    world.uiBinds[i].kind = 0u
    world.uiBinds[i].modelName = modelName
    world.uiBinds[i].fieldName = fieldName
    world.uiBinds[i].i32Val = value
    world.uiBinds[i].f32Val = 0.0f
    world.uiBinds[i].boolVal = 0
    world.uiBinds[i].textVal = ""
    world.uiBindCount = idx + 1u
    return record_world_op(world, 10u, idx)
}

def public stage_ui_bind_f32(var world : Runtime2DWorldCtx; modelName : string; fieldName : string; value : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_finite_f32(value)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 10u, 10ul, 0u, 0u, "non-finite ui float bind")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiBindCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 257u, 256u, "ui bind capacity exceeded")
        return false
    }
    let idx = world.uiBindCount
    let i = int(idx)
    world.uiBinds[i].kind = 1u
    world.uiBinds[i].modelName = modelName
    world.uiBinds[i].fieldName = fieldName
    world.uiBinds[i].i32Val = 0
    world.uiBinds[i].f32Val = value
    world.uiBinds[i].boolVal = 0
    world.uiBinds[i].textVal = ""
    world.uiBindCount = idx + 1u
    return record_world_op(world, 10u, idx)
}

def public stage_ui_bind_bool(var world : Runtime2DWorldCtx; modelName : string; fieldName : string; value : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiBindCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 257u, 256u, "ui bind capacity exceeded")
        return false
    }
    let idx = world.uiBindCount
    let i = int(idx)
    world.uiBinds[i].kind = 2u
    world.uiBinds[i].modelName = modelName
    world.uiBinds[i].fieldName = fieldName
    world.uiBinds[i].i32Val = 0
    world.uiBinds[i].f32Val = 0.0f
    world.uiBinds[i].boolVal = value ? 1 : 0
    world.uiBinds[i].textVal = ""
    world.uiBindCount = idx + 1u
    return record_world_op(world, 10u, idx)
}

def public stage_ui_bind_text(var world : Runtime2DWorldCtx; modelName : string; fieldName : string; utf8Text : string) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiBindCount >= 256u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 10u, 10ul, 257u, 256u, "ui bind capacity exceeded")
        return false
    }
    let idx = world.uiBindCount
    let i = int(idx)
    world.uiBinds[i].kind = 3u
    world.uiBinds[i].modelName = modelName
    world.uiBinds[i].fieldName = fieldName
    world.uiBinds[i].i32Val = 0
    world.uiBinds[i].f32Val = 0.0f
    world.uiBinds[i].boolVal = 0
    world.uiBinds[i].textVal = utf8Text
    world.uiBindCount = idx + 1u
    return record_world_op(world, 10u, idx)
}

def public stage_ui_push_window(var world : Runtime2DWorldCtx; layerMode : int; windowId : string;
                                rmlAsset : string; styleAsset : string; defaultFocusId : string;
                                backdropId : string; handleBack : bool; closeOnBackdrop : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (layerMode < 0 || layerMode > 2) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 11u, 11ul, 0u, 0u, "invalid ui layer mode")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiWindowCount >= 32u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 33u, 32u, "ui window capacity exceeded")
        return false
    }
    let idx = world.uiWindowCount
    let i = int(idx)
    world.uiWindows[i].kind = SCRIPT_UI_WIN_PUSH
    world.uiWindows[i].layerMode = layerMode
    world.uiWindows[i].windowId = windowId
    world.uiWindows[i].rmlAsset = rmlAsset
    world.uiWindows[i].styleAsset = styleAsset
    world.uiWindows[i].defaultFocusId = defaultFocusId
    world.uiWindows[i].backdropId = backdropId
    world.uiWindows[i].handleBack = handleBack ? 1 : 0
    world.uiWindows[i].closeOnBackdrop = closeOnBackdrop ? 1 : 0
    world.uiWindowCount = idx + 1u
    return record_world_op(world, 11u, idx)
}

def public stage_ui_pop_window(var world : Runtime2DWorldCtx) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiWindowCount >= 32u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 33u, 32u, "ui window capacity exceeded")
        return false
    }
    let idx = world.uiWindowCount
    let i = int(idx)
    world.uiWindows[i].kind = SCRIPT_UI_WIN_POP
    world.uiWindows[i].layerMode = 0
    world.uiWindows[i].windowId = ""
    world.uiWindows[i].rmlAsset = ""
    world.uiWindows[i].styleAsset = ""
    world.uiWindows[i].defaultFocusId = ""
    world.uiWindows[i].backdropId = ""
    world.uiWindows[i].handleBack = 1
    world.uiWindows[i].closeOnBackdrop = 0
    world.uiWindowCount = idx + 1u
    return record_world_op(world, 11u, idx)
}

def public stage_ui_close_window(var world : Runtime2DWorldCtx; windowId : string) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiWindowCount >= 32u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 33u, 32u, "ui window capacity exceeded")
        return false
    }
    let idx = world.uiWindowCount
    let i = int(idx)
    world.uiWindows[i].kind = SCRIPT_UI_WIN_CLOSE
    world.uiWindows[i].layerMode = 0
    world.uiWindows[i].windowId = windowId
    world.uiWindows[i].rmlAsset = ""
    world.uiWindows[i].styleAsset = ""
    world.uiWindows[i].defaultFocusId = ""
    world.uiWindows[i].backdropId = ""
    world.uiWindows[i].handleBack = 1
    world.uiWindows[i].closeOnBackdrop = 0
    world.uiWindowCount = idx + 1u
    return record_world_op(world, 11u, idx)
}

def public stage_ui_pop_to_window(var world : Runtime2DWorldCtx; windowId : string) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.uiWindowCount >= 32u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 11u, 11ul, 33u, 32u, "ui window capacity exceeded")
        return false
    }
    let idx = world.uiWindowCount
    let i = int(idx)
    world.uiWindows[i].kind = SCRIPT_UI_WIN_POP_TO
    world.uiWindows[i].layerMode = 0
    world.uiWindows[i].windowId = windowId
    world.uiWindows[i].rmlAsset = ""
    world.uiWindows[i].styleAsset = ""
    world.uiWindows[i].defaultFocusId = ""
    world.uiWindows[i].backdropId = ""
    world.uiWindows[i].handleBack = 1
    world.uiWindows[i].closeOnBackdrop = 0
    world.uiWindowCount = idx + 1u
    return record_world_op(world, 11u, idx)
}

def public stage_locale_switch(var world : Runtime2DWorldCtx; localeTag : string) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 12u, 12ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.localeSwitchCount >= 8u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 12u, 12ul, 9u, 8u, "locale switch capacity exceeded")
        return false
    }
    let idx = world.localeSwitchCount
    world.localeSwitches[int(idx)] = localeTag
    world.localeSwitchCount = idx + 1u
    return record_world_op(world, 12u, idx)
}

def public active_locale_tag(world : Runtime2DWorldCtx) : string { return world.activeLocaleTag }

def public resolve_localized_text(var world : Runtime2DWorldCtx; locKey : string) : string {
    let n = world.locCount < 256u ? int(world.locCount) : 256
    for (i in range(n)) {
        if (world.locKeys[i] == locKey) {
            return world.locValues[i]
        }
    }
    return locKey
}

// --- Group 5: Level & Lifecycle + Error Latch ---

def public request_level_switch(var world : Runtime2DWorldCtx; targetLevelId : uint; targetSceneName : string) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.isResetPhase != 0) {
        latch_first_error(world, 8u, 5u, world.opCount + 1u, 13u, 13ul, 0u, 0u, "lifecycle switch forbidden inside ResetCandidate")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 13u, 13ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.lifecycleCmdCount >= 8u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 13u, 13ul, 9u, 8u, "NanoAOT lifecycle command capacity exceeded")
        return false
    }
    let idx = world.lifecycleCmdCount
    let i = int(idx)
    world.lifecycleCmds[i].kind = 1
    world.lifecycleCmds[i].targetLevelId = targetLevelId
    world.lifecycleCmds[i].targetSceneName = targetSceneName
    world.lifecycleCmds[i].pauseState = 0
    world.lifecycleCmdCount = idx + 1u
    world.hasPendingLifecycle = 1
    return record_world_op(world, 13u, idx)
}

def public request_restart(var world : Runtime2DWorldCtx) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.isResetPhase != 0) {
        latch_first_error(world, 8u, 5u, world.opCount + 1u, 14u, 14ul, 0u, 0u, "lifecycle restart forbidden inside ResetCandidate")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 14u, 14ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.lifecycleCmdCount >= 8u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 14u, 14ul, 9u, 8u, "NanoAOT lifecycle command capacity exceeded")
        return false
    }
    let idx = world.lifecycleCmdCount
    let i = int(idx)
    world.lifecycleCmds[i].kind = 2
    world.lifecycleCmds[i].targetLevelId = 0u
    world.lifecycleCmds[i].targetSceneName = ""
    world.lifecycleCmds[i].pauseState = 0
    world.lifecycleCmdCount = idx + 1u
    world.hasPendingLifecycle = 1
    return record_world_op(world, 14u, idx)
}

def public request_set_paused(var world : Runtime2DWorldCtx; paused : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 15u, 15ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.lifecycleCmdCount >= 8u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 15u, 15ul, 9u, 8u, "NanoAOT lifecycle command capacity exceeded")
        return false
    }
    let idx = world.lifecycleCmdCount
    let i = int(idx)
    world.lifecycleCmds[i].kind = 3
    world.lifecycleCmds[i].targetLevelId = 0u
    world.lifecycleCmds[i].targetSceneName = ""
    world.lifecycleCmds[i].pauseState = paused ? 1 : 0
    world.lifecycleCmdCount = idx + 1u
    world.hasPendingLifecycle = 1
    return record_world_op(world, 15u, idx)
}

def public has_pending_lifecycle_request(world : Runtime2DWorldCtx) : bool {
    return world.hasPendingLifecycle != 0
}

def public has_error_latch(world : Runtime2DWorldCtx) : bool {
    return world.errorLatched != 0 || world.cmdOverflow != 0
}

// ============================================================================
// Group 6 (P21): Unified Presentation Operation Table (16..64), Receipts & Generation
// ============================================================================

def public world_program_generation(world : Runtime2DWorldCtx) : uint64 {
    return world.programGeneration
}

def public presentation_protocol_digest(world : Runtime2DWorldCtx) : string {
    return world.protocolDigest
}

def public first_error_op_index(world : Runtime2DWorldCtx) : uint {
    return world.firstErrorOpIndex
}

def public first_error_code(world : Runtime2DWorldCtx) : uint {
    return world.firstErrorCode
}

def public pres_active_receipt_count(world : Runtime2DWorldCtx) : uint {
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    var active = 0u
    for (i in range(n)) {
        if (world.receiptIds[i] != 0ul) {
            active = active + 1u
        }
    }
    return active
}

def public pres_validate_ticket_generation(world : Runtime2DWorldCtx; ticketWorldKey : uint64;
                                           ticketRequestId : uint64; ticketProgramVersion : uint) : uint {
    if (ticketRequestId == 0ul || ticketWorldKey == 0ul || (ticketWorldKey & 0xFFFFul) == 0ul ||
        (ticketWorldKey >> 16ul) == 0ul || ticketProgramVersion == 0u) {
        return uint(SCRIPT_ERR_INVALID_HANDLE)
    }
    if (ticketWorldKey != world.worldKey) {
        return uint(SCRIPT_ERR_CROSS_CONTEXT)
    }
    if (uint64(ticketProgramVersion) != world.programGeneration) {
        return uint(SCRIPT_ERR_VERSION_MISMATCH)
    }
    return uint(SCRIPT_ERR_OK)
}

// Acknowledgment clears a snapshot slot. Index only the remaining active IDs.
def public pres_receipt_id_at(world : Runtime2DWorldCtx; index : uint) : uint64 {
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    var active = 0u
    for (i in range(n)) {
        let id = world.receiptIds[i]
        if (id != 0ul) {
            if (active == index) {
                return id
            }
            active = active + 1u
        }
    }
    return 0ul
}

def public pres_receipt_exists(world : Runtime2DWorldCtx; requestId : uint64) : bool {
    if (requestId == 0ul) {
        return false
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return true
        }
    }
    return false
}

def public pres_receipt_status(world : Runtime2DWorldCtx; requestId : uint64) : int {
    if (requestId == 0ul) {
        return 0
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return world.receiptStatuses[i]
        }
    }
    return 0
}

def public pres_receipt_error(world : Runtime2DWorldCtx; requestId : uint64) : uint {
    if (requestId == 0ul) {
        return 0u
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return world.receiptErrorCodes[i]
        }
    }
    return 0u
}

def public pres_receipt_handle(world : Runtime2DWorldCtx; requestId : uint64) : uint64 {
    if (requestId == 0ul) {
        return 0ul
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return world.receiptResultHandles[i]
        }
    }
    return 0ul
}

def public pres_receipt_handle_kind(world : Runtime2DWorldCtx; requestId : uint64) : uint {
    if (requestId == 0ul) {
        return 0u
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return world.receiptHandleKinds[i]
        }
    }
    return 0u
}

def public pres_receipt_handle_generation(world : Runtime2DWorldCtx; requestId : uint64) : uint {
    if (requestId == 0ul) {
        return 0u
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return world.receiptHandleGens[i]
        }
    }
    return 0u
}

def public pres_receipt_play_gen(world : Runtime2DWorldCtx; requestId : uint64) : uint {
    if (requestId == 0ul) {
        return 0u
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            return world.receiptPlayGens[i]
        }
    }
    return 0u
}

def public pres_receipt_ack(var world : Runtime2DWorldCtx; requestId : uint64) : bool {
    if (requestId == 0ul || world.receiptAckCount >= 64u) {
        return false
    }
    let n = world.receiptCount < 64u ? int(world.receiptCount) : 64
    var found = false
    for (i in range(n)) {
        if (world.receiptIds[i] == requestId) {
            world.receiptIds[i] = 0ul
            world.receiptStatuses[i] = SCRIPT_RECEIPT_NONE
            world.receiptErrorCodes[i] = 0u
            world.receiptResultHandles[i] = 0ul
            world.receiptHandleKinds[i] = 0u
            world.receiptHandleGens[i] = 0u
            world.receiptPlayGens[i] = 0u
            found = true
            break
        }
    }
    if (!found) {
        return false
    }
    world.receiptAcks[int(world.receiptAckCount)] = requestId
    world.receiptAckCount = world.receiptAckCount + 1u
    return true
}

def private valid_local_ref(world : Runtime2DWorldCtx; refVal : uint; allowZero : bool) : bool {
    if (refVal == 0u) {
        return allowZero
    }
    return refVal <= world.createdLocalRefCount
}

def private append_pres_cmd(var world : Runtime2DWorldCtx; cmd : WorldPresentationCmd; createsRef : bool) : uint {
    if (!preflight_op_budget(world, cmd.opcode)) {
        return 0u
    }
    let idx = world.presCmdCount
    world.presCmds[int(idx)] = cmd
    world.presCmdCount = idx + 1u
    // Record op & increment unified domain counter (already preflighted above).
    let opIdx = int(world.opCount)
    world.opKinds[opIdx] = cmd.opcode
    world.opIndices[opIdx] = idx
    world.opCount = world.opCount + 1u
    let dom = unified_op_budget_domain(cmd.opcode)
    if (dom == 1u) {
        world.sceneOpCount = world.sceneOpCount + 1u
    } elif (dom == 2u) {
        world.uiOpCount = world.uiOpCount + 1u
    } elif (dom == 3u) {
        world.vfxOpCount = world.vfxOpCount + 1u
    }
    if (createsRef) {
        world.createdLocalRefCount = world.createdLocalRefCount + 1u
        return world.createdLocalRefCount
    }
    return 1u
}

// Family 1: Create & Assemble (16..25)
def public pres_prefab_prewarm(var world : Runtime2DWorldCtx; assetGuid : uint64; scopeId : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (assetGuid == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 16u, 1ul, 0u, 0u, "zero prefab assetGuid")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 16u
    c.assetGuid = assetGuid
    c.keyA = scopeId
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_prefab_instantiate(var world : Runtime2DWorldCtx; assetGuid : uint64; uuidHi : uint64; uuidLo : uint64;
                                   parentLocalRef : uint; scopeId : uint64; x : float; y : float; scaleX : float; scaleY : float) : uint {
    if (world.errorLatched != 0) { return 0u }
    if (assetGuid == 0ul || (uuidHi == 0ul && uuidLo == 0ul) || !valid_local_ref(world, parentLocalRef, true) ||
        !is_finite_f32(x) || !is_finite_f32(y) || !is_valid_scale2d(scaleX, scaleY)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 17u, 1ul, 0u, 0u, "invalid prefab instantiate")
        return 0u
    }
    var c : WorldPresentationCmd
    c.opcode = 17u
    c.assetGuid = assetGuid
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.secondaryLocalRef = parentLocalRef
    c.keyA = scopeId
    c.f0 = x
    c.f1 = y
    c.f2 = scaleX
    c.f3 = scaleY
    return append_pres_cmd(world, c, true)
}

def public pres_prefab_patch(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64;
                             fieldId : uint64; valueBits : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul || fieldId == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 18u, 1ul, 0u, 0u, "invalid prefab patch")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 18u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.keyB = fieldId
    c.valueBits = valueBits
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_component_add(var world : Runtime2DWorldCtx; targetLocalRef : uint; compTypeGuid : uint64; compLocalKey : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compTypeGuid == 0ul || compLocalKey == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 19u, 1ul, 0u, 0u, "invalid component add")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 19u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.keyB = compTypeGuid
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_component_enable(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64; enabled : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 20u, 1ul, 0u, 0u, "invalid component enable")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 20u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.flags = enabled ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_component_set_parent(var world : Runtime2DWorldCtx; childLocalRef : uint; parentLocalRef : uint; keepWorld : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, childLocalRef, false) || !valid_local_ref(world, parentLocalRef, true) ||
        (parentLocalRef != 0u && childLocalRef == parentLocalRef)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 21u, 1ul, 0u, 0u, "invalid component set parent")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 21u
    c.targetLocalRef = childLocalRef
    c.secondaryLocalRef = parentLocalRef
    c.flags = keepWorld ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_component_remove(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 22u, 1ul, 0u, 0u, "invalid component remove")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 22u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_sprite_bind(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64;
                            spriteGuid : uint64; flipX : bool; flipY : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul || spriteGuid == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 23u, 1ul, 0u, 0u, "invalid sprite bind")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 23u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.assetGuid = spriteGuid
    c.flags = (flipX ? 1u : 0u) | (flipY ? 2u : 0u)
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_order_set_group(var world : Runtime2DWorldCtx; targetLocalRef : uint; groupId : uint; axisMode : uint; order : int) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || axisMode > 3u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 24u, 1ul, 0u, 0u, "invalid order set group")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 24u
    c.targetLocalRef = targetLocalRef
    c.u32A = groupId
    c.u32B = axisMode
    c.i32A = order
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_order_insert_at_slot(var world : Runtime2DWorldCtx; targetLocalRef : uint; hostLocalRef : uint; slotKey : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || !valid_local_ref(world, hostLocalRef, false) ||
        slotKey == 0ul || slotKey > 4294967295ul || targetLocalRef == hostLocalRef) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 25u, 1ul, 0u, 0u, "invalid order insert at slot")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 25u
    c.targetLocalRef = targetLocalRef
    c.secondaryLocalRef = hostLocalRef
    c.keyA = slotKey
    return append_pres_cmd(world, c, false) != 0u
}

// Family 2: Character & Skill (26..35)
def public pres_effect_play(var world : Runtime2DWorldCtx; effectAssetGuid : uint64; attachLocalRef : uint;
                            socketKey : uint64; timeDomain : uint; x : float; y : float; scale : float; burstCount : uint) : uint {
    if (world.errorLatched != 0) { return 0u }
    if (effectAssetGuid == 0ul || !valid_local_ref(world, attachLocalRef, true) || timeDomain > 4u ||
        !is_finite_f32(x) || !is_finite_f32(y) || !is_pos_finite(scale)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 26u, 1ul, 0u, 0u, "invalid pres_effect_play")
        return 0u
    }
    var c : WorldPresentationCmd
    c.opcode = 26u
    c.assetGuid = effectAssetGuid
    c.targetLocalRef = attachLocalRef
    c.keyA = socketKey
    c.u32A = timeDomain
    c.u32B = burstCount
    c.f0 = x
    c.f1 = y
    c.f2 = scale
    return append_pres_cmd(world, c, true)
}

def public pres_effect_burst(var world : Runtime2DWorldCtx; instLocalRef : uint; playGen : uint; burstCount : uint; scale : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, instLocalRef, false) || playGen == 0u || !is_pos_finite(scale)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 27u, 1ul, 0u, 0u, "invalid pres_effect_burst")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 27u
    c.targetLocalRef = instLocalRef
    c.u32A = playGen
    c.u32B = burstCount
    c.f2 = scale
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_play_track(var world : Runtime2DWorldCtx; targetLocalRef : uint; trackIndex : uint;
                                 animKey : uint64; loop : bool; mixDurationSec : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || trackIndex >= 16u ||
        animKey == 0ul || animKey > 4294967295ul || !is_nonneg_finite(mixDurationSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 28u, 1ul, 0u, 0u, "invalid spine play track")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 28u
    c.targetLocalRef = targetLocalRef
    c.u32A = trackIndex
    c.keyB = animKey
    c.flags = loop ? 1u : 0u
    c.f2 = mixDurationSec
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_play_track_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                         trackIndex : uint; animKey : uint64; loop : bool; mixDurationSec : float) : bool {
    if (world.errorLatched != 0) { return false }
    if ((uuidHi == 0ul && uuidLo == 0ul) || trackIndex >= 16u ||
        animKey == 0ul || animKey > 4294967295ul || !is_nonneg_finite(mixDurationSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 28u, 1ul, 0u, 0u, "invalid spine play track uuid")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 28u
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.u32A = trackIndex
    c.keyB = animKey
    c.flags = loop ? 1u : 0u
    c.f2 = mixDurationSec
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_play_track_with_mix_table(var world : Runtime2DWorldCtx; targetLocalRef : uint; trackIndex : uint;
                                                animKey : uint64; loop : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || trackIndex >= 16u ||
        animKey == 0ul || animKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 28u, 1ul, 0u, 0u, "invalid spine play mix table")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 28u
    c.targetLocalRef = targetLocalRef
    c.u32A = trackIndex
    c.keyB = animKey
    c.flags = (loop ? 1u : 0u) | 2u
    c.f2 = 0.0f
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_play_track_with_mix_table_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                                        trackIndex : uint; animKey : uint64; loop : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if ((uuidHi == 0ul && uuidLo == 0ul) || trackIndex >= 16u ||
        animKey == 0ul || animKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 28u, 1ul, 0u, 0u, "invalid spine play mix table uuid")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 28u
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.u32A = trackIndex
    c.keyB = animKey
    c.flags = (loop ? 1u : 0u) | 2u
    c.f2 = 0.0f
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_set_skin(var world : Runtime2DWorldCtx; targetLocalRef : uint; skinKey : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || skinKey == 0ul || skinKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 29u, 1ul, 0u, 0u, "invalid spine set skin")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 29u
    c.targetLocalRef = targetLocalRef
    c.keyB = skinKey
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_set_skin_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                       skinKey : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if ((uuidHi == 0ul && uuidLo == 0ul) || skinKey == 0ul || skinKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 29u, 1ul, 0u, 0u, "invalid spine set skin uuid")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 29u
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.keyB = skinKey
    return append_pres_cmd(world, c, false) != 0u
}

def private submit_spine_composite_skin(var world : Runtime2DWorldCtx; targetLocalRef : uint; uuidHi : uint64;
                                        uuidLo : uint64; skinKey0 : uint64; skinKey1 : uint64;
                                        skinKey2 : uint64; skinKey3 : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    let hasUuid = (uuidHi != 0ul || uuidLo != 0ul)
    if (hasUuid ? (targetLocalRef != 0u) : !valid_local_ref(world, targetLocalRef, false)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 29u, 1ul, 0u, 0u, "invalid spine composite target")
        return false
    }
    if (skinKey0 == 0ul || skinKey0 > 4294967295ul || skinKey1 == 0ul || skinKey1 > 4294967295ul ||
        skinKey2 > 4294967295ul || skinKey3 > 4294967295ul || (skinKey2 == 0ul && skinKey3 != 0ul)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 29u, 2ul, 0u, 0u, "invalid spine composite skin keys")
        return false
    }
    var layerCount = 2u
    if (skinKey3 != 0ul) {
        layerCount = 4u
    } elif (skinKey2 != 0ul) {
        layerCount = 3u
    }
    var c : WorldPresentationCmd
    c.opcode = 29u
    c.flags = layerCount
    c.targetLocalRef = targetLocalRef
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.keyB = (skinKey0 & 4294967295ul) | ((skinKey1 & 4294967295ul) << 32ul)
    c.keyA = (skinKey2 & 4294967295ul) | ((skinKey3 & 4294967295ul) << 32ul)
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_set_composite_skin(var world : Runtime2DWorldCtx; targetLocalRef : uint; skinKey0 : uint64;
                                         skinKey1 : uint64; skinKey2 : uint64; skinKey3 : uint64) : bool {
    return submit_spine_composite_skin(world, targetLocalRef, 0ul, 0ul, skinKey0, skinKey1, skinKey2, skinKey3)
}

def public pres_spine_set_composite_skin_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                                 skinKey0 : uint64; skinKey1 : uint64; skinKey2 : uint64;
                                                 skinKey3 : uint64) : bool {
    return submit_spine_composite_skin(world, 0u, uuidHi, uuidLo, skinKey0, skinKey1, skinKey2, skinKey3)
}

def public pres_spine_bind_socket(var world : Runtime2DWorldCtx; targetLocalRef : uint; socketKey : uint64) : uint {
    if (world.errorLatched != 0) { return 0u }
    if (!valid_local_ref(world, targetLocalRef, false) || socketKey == 0ul || socketKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 30u, 1ul, 0u, 0u, "invalid spine bind socket")
        return 0u
    }
    var c : WorldPresentationCmd
    c.opcode = 30u
    c.targetLocalRef = targetLocalRef
    c.keyA = socketKey
    return append_pres_cmd(world, c, true)
}

def public pres_spine_bind_socket_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                          socketKey : uint64) : uint {
    if (world.errorLatched != 0) { return 0u }
    if ((uuidHi == 0ul && uuidLo == 0ul) || socketKey == 0ul || socketKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 30u, 1ul, 0u, 0u, "invalid spine bind socket uuid")
        return 0u
    }
    var c : WorldPresentationCmd
    c.opcode = 30u
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.keyA = socketKey
    return append_pres_cmd(world, c, true)
}

def public pres_spine_split_slot(var world : Runtime2DWorldCtx; targetLocalRef : uint; slotKey : uint64; splitOrder : int) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || slotKey == 0ul || slotKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 31u, 1ul, 0u, 0u, "invalid spine split slot")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 31u
    c.targetLocalRef = targetLocalRef
    c.keyA = slotKey
    c.i32A = splitOrder
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_split_slot_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                         slotKey : uint64; splitOrder : int) : bool {
    if (world.errorLatched != 0) { return false }
    if ((uuidHi == 0ul && uuidLo == 0ul) || slotKey == 0ul || slotKey > 4294967295ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 31u, 1ul, 0u, 0u, "invalid spine split slot uuid")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 31u
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.keyA = slotKey
    c.i32A = splitOrder
    return append_pres_cmd(world, c, false) != 0u
}

def private submit_spine_mix_rule(var world : Runtime2DWorldCtx; targetLocalRef : uint; uuidHi : uint64;
                                  uuidLo : uint64; fromAnimKey : uint64; toAnimKey : uint64;
                                  durationSec : float) : bool {
    if (world.errorLatched != 0) { return false }
    let hasUuid = (uuidHi != 0ul || uuidLo != 0ul)
    if (hasUuid ? (targetLocalRef != 0u) : !valid_local_ref(world, targetLocalRef, false)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 28u, 1ul, 0u, 0u, "invalid spine mix rule target")
        return false
    }
    if (fromAnimKey > 4294967295ul || toAnimKey > 4294967295ul ||
        ((fromAnimKey == 0ul) != (toAnimKey == 0ul)) || !is_nonneg_finite(durationSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 28u, 2ul, 0u, 0u, "invalid spine mix rule")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 28u
    c.auxKind = 1u
    c.targetLocalRef = targetLocalRef
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.keyA = fromAnimKey
    c.keyB = toAnimKey
    c.f2 = durationSec
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_set_mix_rule(var world : Runtime2DWorldCtx; targetLocalRef : uint; fromAnimKey : uint64;
                                   toAnimKey : uint64; durationSec : float) : bool {
    return submit_spine_mix_rule(world, targetLocalRef, 0ul, 0ul, fromAnimKey, toAnimKey, durationSec)
}

def public pres_spine_set_mix_rule_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                           fromAnimKey : uint64; toAnimKey : uint64; durationSec : float) : bool {
    return submit_spine_mix_rule(world, 0u, uuidHi, uuidLo, fromAnimKey, toAnimKey, durationSec)
}

def private submit_spine_event_vfx(var world : Runtime2DWorldCtx; targetLocalRef : uint; uuidHi : uint64;
                                   uuidLo : uint64; eventKey : uint64; vfxAssetGuid : uint64; socketKey : uint64;
                                   burstCount : uint; tintRgba : uint; scale : float) : bool {
    if (world.errorLatched != 0) { return false }
    let hasUuid = (uuidHi != 0ul || uuidLo != 0ul)
    if (hasUuid ? (targetLocalRef != 0u) : !valid_local_ref(world, targetLocalRef, false)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 27u, 1ul, 0u, 0u, "invalid spine event vfx target")
        return false
    }
    if (eventKey == 0ul || eventKey > 4294967295ul || vfxAssetGuid == 0ul || socketKey > 4294967295ul ||
        burstCount == 0u || !is_pos_finite(scale)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 27u, 2ul, 0u, 0u, "invalid spine event vfx rule")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 27u
    c.auxKind = 2u
    c.targetLocalRef = targetLocalRef
    c.uuidHigh = uuidHi
    c.uuidLow = uuidLo
    c.assetGuid = vfxAssetGuid
    c.keyA = eventKey
    c.keyB = socketKey
    c.u32B = burstCount
    c.u32C = tintRgba
    c.f2 = scale
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_spine_bind_event_vfx(var world : Runtime2DWorldCtx; targetLocalRef : uint; eventKey : uint64;
                                     vfxAssetGuid : uint64; socketKey : uint64; burstCount : uint; tintRgba : uint;
                                     scale : float) : bool {
    return submit_spine_event_vfx(world, targetLocalRef, 0ul, 0ul, eventKey, vfxAssetGuid, socketKey, burstCount,
                                  tintRgba, scale)
}

def public pres_spine_bind_event_vfx_by_uuid(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                                             eventKey : uint64; vfxAssetGuid : uint64; socketKey : uint64;
                                             burstCount : uint; tintRgba : uint; scale : float) : bool {
    return submit_spine_event_vfx(world, 0u, uuidHi, uuidLo, eventKey, vfxAssetGuid, socketKey, burstCount, tintRgba,
                                  scale)
}

def private check_spine_event_index(var world : Runtime2DWorldCtx; index : uint) : bool {
    if (index < world.spineEventCount && index < 64u) {
        return true
    }
    latch_world_fault(world, 2u, "spine animation event index out of range")
    return false
}

def public spine_anim_event_count(world : Runtime2DWorldCtx) : uint {
    return world.spineEventCount < 64u ? world.spineEventCount : 64u
}
def public spine_anim_event_actor_uuid_hi(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].actorUuidHigh : 0ul
}
def public spine_anim_event_actor_uuid_lo(var world : Runtime2DWorldCtx; index : uint) : uint64 {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].actorUuidLow : 0ul
}
def public spine_anim_event_key(var world : Runtime2DWorldCtx; index : uint) : uint {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].eventKey : 0u
}
def public spine_anim_event_track(var world : Runtime2DWorldCtx; index : uint) : uint {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].trackIndex : 0u
}
def public spine_anim_event_int_value(var world : Runtime2DWorldCtx; index : uint) : int {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].intValue : 0
}
def public spine_anim_event_float_value(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].floatValue : 0.0f
}
def public spine_anim_event_time_sec(var world : Runtime2DWorldCtx; index : uint) : float {
    return check_spine_event_index(world, index) ? world.spineEvents[int(index)].eventTimeSec : 0.0f
}

def public pres_time_set_rate(var world : Runtime2DWorldCtx; targetLocalRef : uint; timeDomain : uint; rate : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (timeDomain <= 1u || timeDomain > 4u) {
        latch_first_error(world, 8u, 5u, world.opCount + 1u, 32u, 1ul, 0u, 0u, "cannot rewrite fixed clock domain")
        return false
    }
    if (!valid_local_ref(world, targetLocalRef, true) || !is_nonneg_finite(rate)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 32u, 2ul, 0u, 0u, "invalid time set rate")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 32u
    c.targetLocalRef = targetLocalRef
    c.u32A = timeDomain
    c.f0 = rate
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_time_pause(var world : Runtime2DWorldCtx; targetLocalRef : uint; timeDomain : uint; paused : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (timeDomain <= 1u || timeDomain > 4u) {
        latch_first_error(world, 8u, 5u, world.opCount + 1u, 33u, 1ul, 0u, 0u, "cannot pause fixed clock domain")
        return false
    }
    if (!valid_local_ref(world, targetLocalRef, true)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 33u, 2ul, 0u, 0u, "invalid time pause")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 33u
    c.targetLocalRef = targetLocalRef
    c.u32A = timeDomain
    c.flags = paused ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_time_restart(var world : Runtime2DWorldCtx; targetLocalRef : uint; timeDomain : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (timeDomain <= 1u || timeDomain > 4u) {
        latch_first_error(world, 8u, 5u, world.opCount + 1u, 34u, 1ul, 0u, 0u, "cannot restart fixed clock domain")
        return false
    }
    if (!valid_local_ref(world, targetLocalRef, true)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 34u, 2ul, 0u, 0u, "invalid time restart")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 34u
    c.targetLocalRef = targetLocalRef
    c.u32A = timeDomain
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_time_subscribe(var world : Runtime2DWorldCtx; targetLocalRef : uint; eventKey : uint64;
                               subKey : uint64; playGen : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || eventKey == 0ul || subKey == 0ul || playGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 35u, 1ul, 0u, 0u, "invalid time subscribe")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 35u
    c.targetLocalRef = targetLocalRef
    c.keyA = eventKey
    c.keyB = subKey
    c.u32A = playGen
    return append_pres_cmd(world, c, false) != 0u
}

// Family 3: Property & Draw (36..49)
def public pres_material_set_param(var world : Runtime2DWorldCtx; targetLocalRef : uint; matSlotId : uint;
                                   paramId : uint64; valType : uint; v0 : float; v1 : float; v2 : float; v3 : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || paramId == 0ul ||
        !is_finite_f32(v0) || !is_finite_f32(v1) || !is_finite_f32(v2) || !is_finite_f32(v3)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 36u, 1ul, 0u, 0u, "invalid material set param")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 36u
    c.targetLocalRef = targetLocalRef
    c.u32A = matSlotId
    c.u32B = valType
    c.keyB = paramId
    c.f0 = v0
    c.f1 = v1
    c.f2 = v2
    c.f3 = v3
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_material_clear_param(var world : Runtime2DWorldCtx; targetLocalRef : uint; matSlotId : uint; paramId : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || paramId == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 37u, 1ul, 0u, 0u, "invalid material clear param")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 37u
    c.targetLocalRef = targetLocalRef
    c.u32A = matSlotId
    c.keyB = paramId
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_tween_sequence(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64;
                               propId : uint64; fromVal : float; toVal : float; durationSec : float;
                               easeKind : uint; timeDomain : uint) : uint {
    if (world.errorLatched != 0) { return 0u }
    if (timeDomain <= 1u || timeDomain > 4u) {
        latch_first_error(world, 8u, 5u, world.opCount + 1u, 38u, 3ul, 0u, 0u, "invalid tween clock domain")
        return 0u
    }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul || propId == 0ul ||
        !is_finite_f32(fromVal) || !is_finite_f32(toVal) || !is_nonneg_finite(durationSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 38u, 1ul, 0u, 0u, "invalid tween sequence")
        return 0u
    }
    var c : WorldPresentationCmd
    c.opcode = 38u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.keyB = propId
    c.u32A = timeDomain
    c.u32B = easeKind
    c.f0 = fromVal
    c.f1 = toVal
    c.f2 = durationSec
    return append_pres_cmd(world, c, true)
}

def private valid_control_target(world : Runtime2DWorldCtx; localRef : uint; handle : uint64) : bool {
    return handle == 0ul ? valid_local_ref(world, localRef, false) : (localRef == 0u && handle < 4294967295ul)
}

def private submit_tween_control(var world : Runtime2DWorldCtx; tweenLocalRef : uint; tweenHandle : uint64;
                                  playGen : uint; action : uint; seekSec : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_control_target(world, tweenLocalRef, tweenHandle)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 39u, 1ul, 0u, 0u, "invalid tween target")
        return false
    }
    if (playGen == 0u || action > 3u || !is_nonneg_finite(seekSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 39u, 2ul, 0u, 0u, "invalid tween control")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 39u
    c.targetLocalRef = tweenLocalRef
    c.keyA = tweenHandle
    c.u32A = playGen
    c.u32B = action
    c.f3 = seekSec
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_tween_control(var world : Runtime2DWorldCtx; tweenLocalRef : uint; playGen : uint;
                              action : uint; seekSec : float) : bool {
    return submit_tween_control(world, tweenLocalRef, 0ul, playGen, action, seekSec)
}

def public pres_tween_control_handle(var world : Runtime2DWorldCtx; tweenHandle : uint64; playGen : uint;
                                     action : uint; seekSec : float) : bool {
    return submit_tween_control(world, 0u, tweenHandle, playGen, action, seekSec)
}

def public pres_geometry_set_points(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64;
                                    pointCount : uint; width : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul ||
        pointCount == 0u || pointCount > 64u || !is_pos_finite(width)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 40u, 1ul, 0u, 0u, "invalid geometry set points")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 40u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.u32C = pointCount
    c.f3 = width
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_geometry_attach_endpoints(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64;
                                          startLocalRef : uint; endLocalRef : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul ||
        !valid_local_ref(world, startLocalRef, false) || !valid_local_ref(world, endLocalRef, false)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 41u, 1ul, 0u, 0u, "invalid geometry attach endpoints")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 41u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.secondaryLocalRef = startLocalRef
    c.auxLocalRef = endLocalRef
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_draw_begin(var world : Runtime2DWorldCtx; cameraId : uint; layerOrder : int) : bool {
    if (world.errorLatched != 0) { return false }
    if (cameraId == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 42u, 1ul, 0u, 0u, "invalid draw begin")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 42u
    c.u32A = cameraId
    c.i32A = layerOrder
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_draw_sector(var world : Runtime2DWorldCtx; x : float; y : float; radius : float; facingRad : float;
                            angleRad : float; colorRgba : uint; segments : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (!is_finite_f32(x) || !is_finite_f32(y) || !is_pos_finite(radius) || !is_finite_f32(facingRad) ||
        !is_finite_f32(angleRad) || segments == 0u || segments > 256u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 43u, 1ul, 0u, 0u, "invalid draw sector")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 43u
    c.f0 = x
    c.f1 = y
    c.f2 = radius
    c.f3 = facingRad
    c.f4 = angleRad
    c.u32B = colorRgba
    c.u32C = segments
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_draw_polyline(var world : Runtime2DWorldCtx; x0 : float; y0 : float; x1 : float; y1 : float;
                              width : float; colorRgba : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (!is_finite_f32(x0) || !is_finite_f32(y0) || !is_finite_f32(x1) || !is_finite_f32(y1) || !is_pos_finite(width)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 44u, 1ul, 0u, 0u, "invalid draw polyline")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 44u
    c.f0 = x0
    c.f1 = y0
    c.f2 = x1
    c.f3 = width
    c.f4 = y1
    c.u32C = colorRgba
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_draw_end(var world : Runtime2DWorldCtx) : bool {
    if (world.errorLatched != 0) { return false }
    var c : WorldPresentationCmd
    c.opcode = 45u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_mask_push(var world : Runtime2DWorldCtx; canvasId : uint; maskLocalRef : uint;
                          softEdge : float; inverted : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (canvasId == 0u || !valid_local_ref(world, maskLocalRef, false) || !is_nonneg_finite(softEdge)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 46u, 1ul, 0u, 0u, "invalid mask push")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 46u
    c.u32A = canvasId
    c.targetLocalRef = maskLocalRef
    c.f2 = softEdge
    c.flags = inverted ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_mask_bind(var world : Runtime2DWorldCtx; targetLocalRef : uint; maskAssetGuid : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || maskAssetGuid == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 47u, 1ul, 0u, 0u, "invalid mask bind")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 47u
    c.targetLocalRef = targetLocalRef
    c.assetGuid = maskAssetGuid
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_mask_pop(var world : Runtime2DWorldCtx; canvasId : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (canvasId == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 48u, 1ul, 0u, 0u, "invalid mask pop")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 48u
    c.u32A = canvasId
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_quality_request_tier(var world : Runtime2DWorldCtx; tierId : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (tierId > 3u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 49u, 1ul, 0u, 0u, "invalid quality tier")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 49u
    c.u32C = tierId
    return append_pres_cmd(world, c, false) != 0u
}

// Family 4: Camera, RT & UI (50..58)
def public pres_camera_follow(var world : Runtime2DWorldCtx; cameraId : uint; targetLocalRef : uint; damping : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (cameraId == 0u || !valid_local_ref(world, targetLocalRef, false) || !is_nonneg_finite(damping)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 50u, 1ul, 0u, 0u, "invalid camera follow")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 50u
    c.u32A = cameraId
    c.targetLocalRef = targetLocalRef
    c.f0 = damping
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_camera_shake(var world : Runtime2DWorldCtx; cameraId : uint; amplitude : float; durationSec : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (cameraId == 0u || !is_nonneg_finite(amplitude) || !is_nonneg_finite(durationSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 51u, 1ul, 0u, 0u, "invalid camera shake")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 51u
    c.u32A = cameraId
    c.f0 = amplitude
    c.f1 = durationSec
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_camera_parallax(var world : Runtime2DWorldCtx; layerId : uint; cameraId : uint; factorX : float; factorY : float) : bool {
    if (world.errorLatched != 0) { return false }
    if (layerId == 0u || cameraId == 0u || !is_finite_f32(factorX) || !is_finite_f32(factorY)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 52u, 1ul, 0u, 0u, "invalid camera parallax")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 52u
    c.u32A = cameraId
    c.u32C = layerId
    c.f0 = factorX
    c.f1 = factorY
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_target_create(var world : Runtime2DWorldCtx; width : uint; height : uint; format : uint; scopeId : uint64) : uint {
    if (world.errorLatched != 0) { return 0u }
    if (width == 0u || height == 0u || width > 4096u || height > 4096u || scopeId == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 53u, 1ul, 0u, 0u, "invalid target create")
        return 0u
    }
    var c : WorldPresentationCmd
    c.opcode = 53u
    c.u32A = width
    c.u32B = height
    c.u32C = format
    c.keyA = scopeId
    return append_pres_cmd(world, c, true)
}

def public pres_target_route(var world : Runtime2DWorldCtx; cameraId : uint; rootLocalRef : uint; targetLocalRef : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (cameraId == 0u || !valid_local_ref(world, rootLocalRef, false) || !valid_local_ref(world, targetLocalRef, false)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 54u, 1ul, 0u, 0u, "invalid target route")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 54u
    c.u32A = cameraId
    c.targetLocalRef = rootLocalRef
    c.secondaryLocalRef = targetLocalRef
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_target_read_async(var world : Runtime2DWorldCtx; targetLocalRef : uint; requestTag : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || requestTag == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 55u, 1ul, 0u, 0u, "invalid target read async")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 55u
    c.targetLocalRef = targetLocalRef
    c.valueBits = requestTag
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_ui_bind_image(var world : Runtime2DWorldCtx; winLeaseId : uint64; slotKey : uint64;
                              targetLocalRef : uint; bindGen : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (winLeaseId == 0ul || slotKey == 0ul || !valid_local_ref(world, targetLocalRef, false) || bindGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 56u, 1ul, 0u, 0u, "invalid ui bind image")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 56u
    c.keyA = winLeaseId
    c.keyB = slotKey
    c.targetLocalRef = targetLocalRef
    c.u32B = bindGen
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_ui_bind_visual(var world : Runtime2DWorldCtx; winLeaseId : uint64; slotKey : uint64;
                               visualLocalRef : uint; bindGen : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (winLeaseId == 0ul || slotKey == 0ul || !valid_local_ref(world, visualLocalRef, false) || bindGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 57u, 1ul, 0u, 0u, "invalid ui bind visual")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 57u
    c.keyA = winLeaseId
    c.keyB = slotKey
    c.targetLocalRef = visualLocalRef
    c.u32B = bindGen
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_ui_unbind(var world : Runtime2DWorldCtx; winLeaseId : uint64; slotKey : uint64; bindGen : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (winLeaseId == 0ul || slotKey == 0ul || bindGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 58u, 1ul, 0u, 0u, "invalid ui unbind")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 58u
    c.keyA = winLeaseId
    c.keyB = slotKey
    c.u32B = bindGen
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_ui_bind_declared_visual(var world : Runtime2DWorldCtx; windowKey : uint64; slotKey : uint64;
                                         visualLocalRef : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (windowKey == 0ul || slotKey == 0ul || !valid_local_ref(world, visualLocalRef, false)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 57u, 1ul, 0u, 0u, "invalid declared visual")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 57u
    c.flags = 1u
    c.keyA = windowKey
    c.keyB = slotKey
    c.targetLocalRef = visualLocalRef
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_ui_unbind_declared(var world : Runtime2DWorldCtx; windowKey : uint64; slotKey : uint64) : bool {
    if (world.errorLatched != 0) { return false }
    if (windowKey == 0ul || slotKey == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 58u, 1ul, 0u, 0u, "invalid declared unbind")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 58u
    c.flags = 1u
    c.keyA = windowKey
    c.keyB = slotKey
    return append_pres_cmd(world, c, false) != 0u
}

// Family 5: Stop & Recycle (59..64)
def public pres_effect_detach(var world : Runtime2DWorldCtx; instLocalRef : uint; playGen : uint; keepWorld : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, instLocalRef, false) || playGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 59u, 1ul, 0u, 0u, "invalid effect detach")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 59u
    c.targetLocalRef = instLocalRef
    c.u32A = playGen
    c.flags = keepWorld ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def private submit_effect_control(var world : Runtime2DWorldCtx; opcode : uint; instLocalRef : uint;
                                  instHandle : uint64; playGen : uint; keepTail : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_control_target(world, instLocalRef, instHandle) || playGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, opcode, 1ul, 0u, 0u, "invalid effect control")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = opcode
    c.targetLocalRef = instLocalRef
    c.keyA = instHandle
    c.u32A = playGen
    c.flags = keepTail ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_effect_stop_emission(var world : Runtime2DWorldCtx; instLocalRef : uint; playGen : uint; keepTail : bool) : bool {
    return submit_effect_control(world, 60u, instLocalRef, 0ul, playGen, keepTail)
}

def public pres_effect_stop_emission_handle(var world : Runtime2DWorldCtx; instHandle : uint64; playGen : uint;
                                            keepTail : bool) : bool {
    return submit_effect_control(world, 60u, 0u, instHandle, playGen, keepTail)
}

def public pres_effect_release(var world : Runtime2DWorldCtx; instLocalRef : uint; playGen : uint) : bool {
    return submit_effect_control(world, 61u, instLocalRef, 0ul, playGen, false)
}

def public pres_effect_release_handle(var world : Runtime2DWorldCtx; instHandle : uint64; playGen : uint) : bool {
    return submit_effect_control(world, 61u, 0u, instHandle, playGen, false)
}

def public pres_geometry_stop_sampling(var world : Runtime2DWorldCtx; targetLocalRef : uint; compLocalKey : uint64; keepTail : bool) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || compLocalKey == 0ul) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 62u, 1ul, 0u, 0u, "invalid geometry stop sampling")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 62u
    c.targetLocalRef = targetLocalRef
    c.keyA = compLocalKey
    c.flags = keepTail ? 1u : 0u
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_target_release(var world : Runtime2DWorldCtx; targetLocalRef : uint; deviceGen : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (!valid_local_ref(world, targetLocalRef, false) || deviceGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 63u, 1ul, 0u, 0u, "invalid target release")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 63u
    c.targetLocalRef = targetLocalRef
    c.u32A = deviceGen
    return append_pres_cmd(world, c, false) != 0u
}

def public pres_scope_retire(var world : Runtime2DWorldCtx; scopeId : uint64; scopeGen : uint) : bool {
    if (world.errorLatched != 0) { return false }
    if (scopeId == 0ul || scopeGen == 0u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 64u, 1ul, 0u, 0u, "invalid scope retire")
        return false
    }
    var c : WorldPresentationCmd
    c.opcode = 64u
    c.keyA = scopeId
    c.u32A = scopeGen
    return append_pres_cmd(world, c, false) != 0u
}

// ============================================================================
// Wave 11: Spatial 2D Queries & Camera2D Feel Controls (1:1 Interpreter Parity)
// ============================================================================

def private entity_passes_spatial_filter(e : WorldEntitySnapshot; layerMask : uint; activeOnly : bool) : bool {
    if (e.alive == 0 || layerMask == 0u) {
        return false
    }
    if (activeOnly && e.active == 0) {
        return false
    }
    if ((e.layerMask & layerMask) == 0u) {
        return false
    }
    return true
}

def public world_query_count_in_rect_filtered(var world : Runtime2DWorldCtx; minX : float; minY : float; maxX : float;
                                              maxY : float; layerMask : uint; activeOnly : bool;
                                              boundsMode : uint) : uint {
    if (world.errorLatched != 0) {
        return 0u
    }
    if (!is_finite_f32(minX) || !is_finite_f32(minY) || !is_finite_f32(maxX) || !is_finite_f32(maxY) ||
        maxX < minX || maxY < minY || !is_finite_f32(maxX - minX) || !is_finite_f32(maxY - minY) ||
        !is_finite_f32(minX + (maxX - minX)) || !is_finite_f32(minY + (maxY - minY)) || boundsMode > 2u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 0u, 55ul, 0u, 0u, "invalid spatial query rect")
        return 0u
    }
    if (layerMask == 0u) {
        return 0u
    }
    let rectMinX = double(minX)
    let rectMinY = double(minY)
    let rectMaxX = rectMinX + double(maxX - minX)
    let rectMaxY = rectMinY + double(maxY - minY)
    let useBounds = (boundsMode != 1u)
    let n = world.entityCount < 1024u ? int(world.entityCount) : 1024
    var matched = 0u
    for (i in range(n)) {
        if (!entity_passes_spatial_filter(world.entities[i], layerMask, activeOnly)) {
            continue
        }
        let wx = double(world.entities[i].worldX)
        let wy = double(world.entities[i].worldY)
        var boxMinX = wx
        var boxMaxX = wx
        var boxMinY = wy
        var boxMaxY = wy
        if (useBounds) {
            if (world.entities[i].hasWorldAabb != 0) {
                boxMinX = world.entities[i].aabbMinX
                boxMinY = world.entities[i].aabbMinY
                boxMaxX = world.entities[i].aabbMaxX
                boxMaxY = world.entities[i].aabbMaxY
            } else {
                let hx = double(world.entities[i].aabbHalfX)
                let hy = double(world.entities[i].aabbHalfY)
                boxMinX = wx - hx
                boxMaxX = wx + hx
                boxMinY = wy - hy
                boxMaxY = wy + hy
            }
        }
        if (boxMinX <= rectMaxX && boxMaxX >= rectMinX && boxMinY <= rectMaxY && boxMaxY >= rectMinY) {
            matched = matched + 1u
        }
    }
    return matched
}

def public world_query_count_in_rect(var world : Runtime2DWorldCtx; minX : float; minY : float; maxX : float; maxY : float) : uint {
    return world_query_count_in_rect_filtered(world, minX, minY, maxX, maxY, 0xFFFFFFFFu, true, 0u)
}

def public world_query_count_in_radius_filtered(var world : Runtime2DWorldCtx; cx : float; cy : float; radius : float;
                                                layerMask : uint; activeOnly : bool; boundsMode : uint) : uint {
    if (world.errorLatched != 0) {
        return 0u
    }
    if (!is_finite_f32(cx) || !is_finite_f32(cy) || !is_nonneg_finite(radius) || boundsMode > 2u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 0u, 55ul, 0u, 0u, "invalid spatial query radius")
        return 0u
    }
    if (layerMask == 0u) {
        return 0u
    }
    let centerX = double(cx)
    let centerY = double(cy)
    let radiusD = double(radius)
    let radiusSq = radiusD * radiusD
    let useBounds = (boundsMode != 1u)
    let n = world.entityCount < 1024u ? int(world.entityCount) : 1024
    var matched = 0u
    for (i in range(n)) {
        if (!entity_passes_spatial_filter(world.entities[i], layerMask, activeOnly)) {
            continue
        }
        let wx = double(world.entities[i].worldX)
        let wy = double(world.entities[i].worldY)
        var boxMinX = wx
        var boxMaxX = wx
        var boxMinY = wy
        var boxMaxY = wy
        if (useBounds) {
            if (world.entities[i].hasWorldAabb != 0) {
                boxMinX = world.entities[i].aabbMinX
                boxMinY = world.entities[i].aabbMinY
                boxMaxX = world.entities[i].aabbMaxX
                boxMaxY = world.entities[i].aabbMaxY
            } else {
                let hx = double(world.entities[i].aabbHalfX)
                let hy = double(world.entities[i].aabbHalfY)
                boxMinX = wx - hx
                boxMaxX = wx + hx
                boxMinY = wy - hy
                boxMaxY = wy + hy
            }
        }
        let clampedX = centerX < boxMinX ? boxMinX : (centerX > boxMaxX ? boxMaxX : centerX)
        let clampedY = centerY < boxMinY ? boxMinY : (centerY > boxMaxY ? boxMaxY : centerY)
        let dx = centerX - clampedX
        let dy = centerY - clampedY
        if (dx * dx + dy * dy <= radiusSq) {
            matched = matched + 1u
        }
    }
    return matched
}

def public world_query_count_in_radius(var world : Runtime2DWorldCtx; cx : float; cy : float; radius : float) : uint {
    return world_query_count_in_radius_filtered(world, cx, cy, radius, 0xFFFFFFFFu, true, 0u)
}

def private clear_nearest_entity_result(var world : Runtime2DWorldCtx) {
    world.nearestHit = 0
    world.nearestWorldKey = 0ul
    world.nearestUuidHigh = 0ul
    world.nearestUuidLow = 0ul
    world.nearestEntityIndex = -1
    world.nearestDistSq = 0.0f
}

def private find_nearest_entity_impl(var world : Runtime2DWorldCtx; cx : float; cy : float;
                                     hasMaxRadius : bool; maxRadius : float;
                                     layerMask : uint; activeOnly : bool; boundsMode : uint) : bool {
    clear_nearest_entity_result(world)
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_finite_f32(cx) || !is_finite_f32(cy) || (hasMaxRadius && !is_nonneg_finite(maxRadius)) || boundsMode > 2u) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 0u, 55ul, 0u, 0u, "invalid nearest entity query")
        return false
    }
    if (layerMask == 0u) {
        return false
    }
    let ox = double(cx)
    let oy = double(cy)
    let maxRadiusD = double(maxRadius)
    let maxRadiusSq = maxRadiusD * maxRadiusD
    let useBounds = (boundsMode == 2u)
    let n = world.entityCount < 1024u ? int(world.entityCount) : 1024
    var hasBest = false
    var bestDistSq = 0.0lf
    var bestHi = 0ul
    var bestLo = 0ul
    var bestIdx = -1
    for (i in range(n)) {
        if (!entity_passes_spatial_filter(world.entities[i], layerMask, activeOnly)) {
            continue
        }
        var distSq = 0.0lf
        if (useBounds) {
            var boxMinX = 0.0lf
            var boxMinY = 0.0lf
            var boxMaxX = 0.0lf
            var boxMaxY = 0.0lf
            if (world.entities[i].hasWorldAabb != 0) {
                boxMinX = world.entities[i].aabbMinX
                boxMinY = world.entities[i].aabbMinY
                boxMaxX = world.entities[i].aabbMaxX
                boxMaxY = world.entities[i].aabbMaxY
            } else {
                let wx = double(world.entities[i].worldX)
                let wy = double(world.entities[i].worldY)
                let hx = double(world.entities[i].aabbHalfX)
                let hy = double(world.entities[i].aabbHalfY)
                boxMinX = wx - hx
                boxMaxX = wx + hx
                boxMinY = wy - hy
                boxMaxY = wy + hy
            }
            let clampedX = ox < boxMinX ? boxMinX : (ox > boxMaxX ? boxMaxX : ox)
            let clampedY = oy < boxMinY ? boxMinY : (oy > boxMaxY ? boxMaxY : oy)
            let dx = ox - clampedX
            let dy = oy - clampedY
            distSq = dx * dx + dy * dy
        } else {
            let dx = double(world.entities[i].worldX) - ox
            let dy = double(world.entities[i].worldY) - oy
            distSq = dx * dx + dy * dy
        }
        if (hasMaxRadius && !(distSq <= maxRadiusSq)) {
            continue
        }
        let hi = world.entities[i].uuidHigh
        let lo = world.entities[i].uuidLow
        if (hasBest) {
            if (distSq > bestDistSq) {
                continue
            }
            if (distSq == bestDistSq && !(hi < bestHi || (hi == bestHi && lo < bestLo))) {
                continue
            }
        }
        hasBest = true
        bestDistSq = distSq
        bestHi = hi
        bestLo = lo
        bestIdx = i
    }
    if (!hasBest) {
        return false
    }
    let maxFloat = 3.4028234663852886e+38lf
    world.nearestHit = 1
    world.nearestWorldKey = world.worldKey
    world.nearestUuidHigh = bestHi
    world.nearestUuidLow = bestLo
    world.nearestEntityIndex = bestIdx
    world.nearestDistSq = bestDistSq > maxFloat ? 3.4028234663852886e+38f : float(bestDistSq)
    return true
}

def public world_find_nearest_entity_filtered(var world : Runtime2DWorldCtx; cx : float; cy : float; maxRadius : float;
                                              layerMask : uint; activeOnly : bool; boundsMode : uint) : bool {
    return find_nearest_entity_impl(world, cx, cy, true, maxRadius, layerMask, activeOnly, boundsMode)
}

def public world_find_nearest_entity_filtered_uuid(var world : Runtime2DWorldCtx; cx : float; cy : float;
                                                   layerMask : uint; activeOnly : bool; boundsMode : uint) : bool {
    return find_nearest_entity_impl(world, cx, cy, false, 0.0f, layerMask, activeOnly, boundsMode)
}

def public world_find_nearest_entity_uuid(var world : Runtime2DWorldCtx; cx : float; cy : float; maxRadius : float) : bool {
    return world_find_nearest_entity_filtered(world, cx, cy, maxRadius, 0xFFFFFFFFu, true, 0u)
}

def public world_find_nearest_entity(var world : Runtime2DWorldCtx; cx : float; cy : float; maxRadius : float) : uint64 {
    if (!world_find_nearest_entity_uuid(world, cx, cy, maxRadius)) {
        return 0ul
    }
    return world.nearestUuidLow
}

def public world_nearest_entity_hit(world : Runtime2DWorldCtx) : bool {
    return world.nearestHit != 0
}

def public world_nearest_entity_uuid_hi(world : Runtime2DWorldCtx) : uint64 {
    return world.nearestHit != 0 ? world.nearestUuidHigh : 0ul
}

def public world_nearest_entity_uuid_lo(world : Runtime2DWorldCtx) : uint64 {
    return world.nearestHit != 0 ? world.nearestUuidLow : 0ul
}

def public world_nearest_entity_world_key(world : Runtime2DWorldCtx) : uint64 {
    return world.nearestHit != 0 ? world.nearestWorldKey : 0ul
}

def public world_nearest_entity_index(world : Runtime2DWorldCtx) : int {
    return world.nearestHit != 0 ? world.nearestEntityIndex : -1
}

def public world_nearest_entity_dist_sq(world : Runtime2DWorldCtx) : float {
    return world.nearestHit != 0 ? world.nearestDistSq : 0.0f
}

def public camera_add_trauma(var world : Runtime2DWorldCtx; amount : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_nonneg_finite(amount)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 7ul, 0u, 0u, "invalid camera trauma")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = amount
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 1
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public camera_set_world_bounds(var world : Runtime2DWorldCtx; minX : float; minY : float; maxX : float; maxY : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_finite_f32(minX) || !is_finite_f32(minY) || !is_finite_f32(maxX) || !is_finite_f32(maxY) ||
        maxX < minX || maxY < minY || !is_finite_f32(maxX - minX) || !is_finite_f32(maxY - minY) ||
        !is_finite_f32(minX + (maxX - minX)) || !is_finite_f32(minY + (maxY - minY))) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 7ul, 0u, 0u, "invalid camera world bounds")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = minX
    world.cameras[i].y = minY
    world.cameras[i].zoom = maxX
    world.cameras[i].rotation = maxY
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 2
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public camera_set_pixel_snap(var world : Runtime2DWorldCtx; pixelsPerUnit : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_nonneg_finite(pixelsPerUnit)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 7ul, 0u, 0u, "invalid camera pixel snap")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = pixelsPerUnit
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 3
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public camera_reset_shake(var world : Runtime2DWorldCtx) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 7ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = 0.0f
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 4
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

// ============================================================================
// Wave 12: Hitstop, Time-Scale, Haptics & Input Buffer/Combo (1:1 Parity)
// ============================================================================

def public gameplay_trigger_hitstop(var world : Runtime2DWorldCtx; durationSec : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_nonneg_finite(durationSec) || durationSec > 4.0f) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 57ul, 0u, 0u, "invalid hitstop duration")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 57ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 57ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = durationSec == 0.0f ? 0.0f : durationSec
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 5
    world.cameras[i].feelU32A = 0u
    world.cameras[i].feelU32B = 0u
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public gameplay_set_time_scale(var world : Runtime2DWorldCtx; scale : float) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_nonneg_finite(scale) || scale > 4.0f) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 57ul, 0u, 0u, "invalid time scale")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 57ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 57ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = scale == 0.0f ? 0.0f : scale
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 6
    world.cameras[i].feelU32A = 0u
    world.cameras[i].feelU32B = 0u
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public haptics_pulse(var world : Runtime2DWorldCtx; padIndex : uint; lowFreq : float; highFreq : float;
                         durationMs : uint) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (padIndex >= 4u || !is_nonneg_finite(lowFreq) || !is_nonneg_finite(highFreq)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 58ul, 0u, 0u, "invalid haptics pulse")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 58ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 58ul, 65u, 64u, "camera command capacity exceeded")
        return false
    }
    let idx = world.cameraCount
    let i = int(idx)
    let clampedLow = lowFreq == 0.0f ? 0.0f : (lowFreq > 1.0f ? 1.0f : lowFreq)
    let clampedHigh = highFreq == 0.0f ? 0.0f : (highFreq > 1.0f ? 1.0f : highFreq)
    let clampedDur = durationMs > 5000u ? 5000u : durationMs
    world.cameras[i].x = clampedLow
    world.cameras[i].y = clampedHigh
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 7
    world.cameras[i].feelU32A = padIndex
    world.cameras[i].feelU32B = clampedDur
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public camera_configure_shake(var world : Runtime2DWorldCtx; maxOffsetX : float; maxOffsetY : float;
                                  maxRotationRad : float; traumaDecayPerSec : float; frequencyHz : float;
                                  reducedMotion : bool; traumaCurve : uint) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_nonneg_finite(maxOffsetX) || !is_nonneg_finite(maxOffsetY) || !is_nonneg_finite(maxRotationRad) ||
        !is_nonneg_finite(traumaDecayPerSec) || !is_pos_finite(frequencyHz) ||
        (traumaCurve != 2u && traumaCurve != 3u)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 56ul, 0u, 0u, "invalid camera shake config")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 56ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u || world.cameraShakeCmdCount >= 16u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 56ul, 17u, 16u, "camera shake command capacity exceeded")
        return false
    }
    let sIdx = world.cameraShakeCmdCount
    let si = int(sIdx)
    world.cameraShakeCmds[si].maxOffsetX = maxOffsetX
    world.cameraShakeCmds[si].maxOffsetY = maxOffsetY
    world.cameraShakeCmds[si].maxRotationRad = maxRotationRad
    world.cameraShakeCmds[si].traumaDecayPerSec = traumaDecayPerSec
    world.cameraShakeCmds[si].frequencyHz = frequencyHz
    world.cameraShakeCmds[si].reducedMotion = reducedMotion ? 1 : 0
    world.cameraShakeCmds[si].traumaCurve = traumaCurve
    world.cameraShakeCmdCount = sIdx + 1u

    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = 0.0f
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 8
    world.cameras[i].feelU32A = sIdx
    world.cameras[i].feelU32B = 0u
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public camera_configure_follow_deadzone(var world : Runtime2DWorldCtx; enabled : bool; dampingTauSec : float;
                                            deadzoneHalfX : float; deadzoneHalfY : float; deadzoneSoftness : float;
                                            lookaheadTime : float; maxLookaheadDist : float; lookaheadTauSec : float;
                                            targetUuidHi : uint64; targetUuidLo : uint64;
                                            teleportImmediate : bool) : bool {
    if (world.errorLatched != 0) {
        return false
    }
    if (!is_finite_f32(dampingTauSec) || !is_nonneg_finite(deadzoneHalfX) || !is_nonneg_finite(deadzoneHalfY) ||
        !is_nonneg_finite(deadzoneSoftness) || !is_nonneg_finite(lookaheadTime) ||
        !is_nonneg_finite(maxLookaheadDist) || !is_finite_f32(lookaheadTauSec)) {
        latch_first_error(world, 1u, 5u, world.opCount + 1u, 7u, 56ul, 0u, 0u, "invalid camera follow deadzone config")
        return false
    }
    if (world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 56ul, 2049u, 2048u, "total op capacity exceeded")
        return false
    }
    if (world.cameraCount >= 64u || world.cameraFollowCmdCount >= 16u) {
        world.cmdOverflow = 1
        latch_first_error(world, 4u, 6u, world.opCount + 1u, 7u, 56ul, 17u, 16u, "camera follow command capacity exceeded")
        return false
    }
    let fIdx = world.cameraFollowCmdCount
    let fi = int(fIdx)
    world.cameraFollowCmds[fi].enabled = enabled ? 1 : 0
    world.cameraFollowCmds[fi].dampingTauSec = dampingTauSec
    world.cameraFollowCmds[fi].deadzoneHalfX = deadzoneHalfX
    world.cameraFollowCmds[fi].deadzoneHalfY = deadzoneHalfY
    world.cameraFollowCmds[fi].deadzoneSoftness = deadzoneSoftness
    world.cameraFollowCmds[fi].lookaheadTime = lookaheadTime
    world.cameraFollowCmds[fi].maxLookaheadDist = maxLookaheadDist
    world.cameraFollowCmds[fi].lookaheadTauSec = lookaheadTauSec
    world.cameraFollowCmds[fi].targetUuidHigh = targetUuidHi
    world.cameraFollowCmds[fi].targetUuidLow = targetUuidLo
    world.cameraFollowCmds[fi].teleportImmediate = teleportImmediate ? 1 : 0
    world.cameraFollowCmdCount = fIdx + 1u

    let idx = world.cameraCount
    let i = int(idx)
    world.cameras[i].x = 0.0f
    world.cameras[i].y = 0.0f
    world.cameras[i].zoom = 1.0f
    world.cameras[i].rotation = 0.0f
    world.cameras[i].setPosition = 0
    world.cameras[i].setZoom = 0
    world.cameras[i].setRotation = 0
    world.cameras[i].snapImmediate = 0
    world.cameras[i].feelKind = 9
    world.cameras[i].feelU32A = fIdx
    world.cameras[i].feelU32B = 0u
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public camera_snapshot_valid(world : Runtime2DWorldCtx) : bool { return world.cameraSnapshot.valid != 0 }
def public camera_snapshot_generation(world : Runtime2DWorldCtx) : uint64 { return world.cameraSnapshot.cameraGeneration }
def public camera_snapshot_fixed_x(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.fixedX }
def public camera_snapshot_fixed_y(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.fixedY }
def public camera_snapshot_fixed_zoom(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.fixedZoom }
def public camera_snapshot_fixed_rotation(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.fixedRotation }
def public camera_snapshot_visual_x(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.visualX }
def public camera_snapshot_visual_y(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.visualY }
def public camera_snapshot_visual_zoom(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.visualZoom }
def public camera_snapshot_shake_offset_x(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.shakeOffsetX }
def public camera_snapshot_shake_offset_y(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.shakeOffsetY }
def public camera_snapshot_shake_trauma(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.shakeTrauma }
def public camera_snapshot_shake_intensity(world : Runtime2DWorldCtx) : float { return world.cameraSnapshot.shakeIntensity }
def public camera_snapshot_follow_enabled(world : Runtime2DWorldCtx) : bool { return world.cameraSnapshot.followEnabled != 0 }
def public camera_snapshot_reduced_motion(world : Runtime2DWorldCtx) : bool { return world.cameraSnapshot.reducedMotion != 0 }
def public camera_snapshot_pixel_snap(world : Runtime2DWorldCtx) : bool { return world.cameraSnapshot.pixelSnap != 0 }
def public camera_snapshot_clamp_to_bounds(world : Runtime2DWorldCtx) : bool { return world.cameraSnapshot.clampToBounds != 0 }

// ============================================================================
// Group 7: Read-Only UI Component State Feedback (1:1 Parity)
// ============================================================================

def public ui_state_theme_id(world : Runtime2DWorldCtx) : string { return world.uiFeedback.activeThemeId }
def public ui_state_theme_generation(world : Runtime2DWorldCtx) : uint64 { return world.uiFeedback.themeGeneration }
def public ui_active_toast_count(world : Runtime2DWorldCtx) : uint { return world.uiFeedback.activeToastCount }
def public ui_state_queued_toast_count(world : Runtime2DWorldCtx) : uint { return world.uiFeedback.queuedToastCount }
def public ui_state_virtual_list_count(world : Runtime2DWorldCtx) : uint { return world.uiFeedback.activeVirtualListCount }
def public ui_state_has_pending_theme_switch(world : Runtime2DWorldCtx) : bool { return world.uiFeedback.hasPendingThemeSwitch != 0 }
def public ui_state_has_active_confirm(world : Runtime2DWorldCtx) : bool { return world.uiFeedback.hasActiveConfirmDialog != 0 }
def public ui_state_active_confirm_armed(world : Runtime2DWorldCtx) : bool { return world.uiFeedback.activeConfirmArmed != 0 }
def public ui_last_confirm_has_result(world : Runtime2DWorldCtx) : bool { return world.uiFeedback.lastConfirmHasResult != 0 }
def public ui_last_confirm_outcome(world : Runtime2DWorldCtx) : uint { return world.uiFeedback.lastConfirmOutcome }
def public ui_last_confirm_request_tag(world : Runtime2DWorldCtx) : uint64 { return world.uiFeedback.lastConfirmRequestTag }
def public ui_last_confirm_window_id(world : Runtime2DWorldCtx) : string { return world.uiFeedback.lastConfirmWindowId }
def public ui_last_confirm_guard_blocked(world : Runtime2DWorldCtx) : bool { return world.uiFeedback.lastConfirmGuardBlocked != 0 }

def private find_ui_virtual_list_slot(world : Runtime2DWorldCtx; listId : string) : int {
    let n = world.uiVirtualListCount < 16u ? int(world.uiVirtualListCount) : 16
    for (i in range(n)) {
        if (world.uiVirtualLists[i].listId == listId) {
            return i
        }
    }
    return -1
}

def public ui_virtual_list_exists(world : Runtime2DWorldCtx; listId : string) : bool {
    return find_ui_virtual_list_slot(world, listId) >= 0
}
def public ui_virtual_list_total_count(world : Runtime2DWorldCtx; listId : string) : uint {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].totalItemCount : 0u
}
def public ui_virtual_list_first_visible(world : Runtime2DWorldCtx; listId : string) : uint {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].firstVisible : 0u
}
def public ui_virtual_list_visible_count(world : Runtime2DWorldCtx; listId : string) : uint {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].visibleCount : 0u
}
def public ui_virtual_list_selected_index(world : Runtime2DWorldCtx; listId : string) : int {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].selectedItemIndex : -1
}
def public ui_virtual_list_selected_key(world : Runtime2DWorldCtx; listId : string) : uint64 {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].selectedItemKey : 0ul
}
def public ui_virtual_list_scroll_offset(world : Runtime2DWorldCtx; listId : string) : float {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].scrollOffsetPx : 0.0f
}
def public ui_virtual_list_max_scroll_offset(world : Runtime2DWorldCtx; listId : string) : float {
    let idx = find_ui_virtual_list_slot(world, listId)
    return idx >= 0 ? world.uiVirtualLists[idx].maxScrollOffsetPx : 0.0f
}

def public input_consume_buffered(var world : Runtime2DWorldCtx; actionId : uint64) : bool {
    if (world.errorLatched != 0 || actionId == 0ul) {
        return false
    }
    let n = world.bufferedActionCount < 64u ? int(world.bufferedActionCount) : 64
    for (i in range(n)) {
        if (world.bufferedActionIds[i] == actionId) {
            world.bufferedActionIds[i] = 0ul
            if (world.consumedBufferedCount < 64u) {
                world.consumedBufferedIds[int(world.consumedBufferedCount)] = actionId
                world.consumedBufferedCount = world.consumedBufferedCount + 1u
            }
            return true
        }
    }
    return false
}

def public input_has_combo_match(world : Runtime2DWorldCtx; comboId : uint64) : bool {
    if (world.errorLatched != 0 || comboId == 0ul) {
        return false
    }
    let n = world.comboMatchCount < 16u ? int(world.comboMatchCount) : 16
    for (i in range(n)) {
        if (world.comboMatchIds[i] == comboId) {
            return true
        }
    }
    return false
}

def public input_buffered_action_count(world : Runtime2DWorldCtx) : uint {
    if (world.errorLatched != 0) {
        return 0u
    }
    let n = world.bufferedActionCount < 64u ? int(world.bufferedActionCount) : 64
    var active = 0u
    for (i in range(n)) {
        if (world.bufferedActionIds[i] != 0ul) {
            active = active + 1u
        }
    }
    return active
}

def public input_buffered_action_id_at(world : Runtime2DWorldCtx; index : uint) : uint64 {
    if (world.errorLatched != 0 || index >= 64u) {
        return 0ul
    }
    let n = world.bufferedActionCount < 64u ? int(world.bufferedActionCount) : 64
    var active = 0u
    for (i in range(n)) {
        let id = world.bufferedActionIds[i]
        if (id != 0ul) {
            if (active == index) {
                return id
            }
            active = active + 1u
        }
    }
    return 0ul
}

def public input_active_combo_match_count(world : Runtime2DWorldCtx) : uint {
    if (world.errorLatched != 0) {
        return 0u
    }
    return world.comboMatchCount < 16u ? world.comboMatchCount : 16u
}

def public input_active_combo_match_id_at(world : Runtime2DWorldCtx; index : uint) : uint64 {
    if (world.errorLatched != 0 || index >= world.comboMatchCount || index >= 16u) {
        return 0ul
    }
    return world.comboMatchIds[int(index)]
}
