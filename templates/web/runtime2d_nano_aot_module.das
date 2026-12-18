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

    rngState : uint64
    rngInc : uint64
    rngStepsConsumed : uint

    keyBits : uint64[8] // Covers W3C physical keycodes 0..511

    actions : WorldActionState[32]
    actionCount : uint

    pointers : WorldPointerState[16]
    pointerCount : uint

    uiEvents : WorldUiActionEvent[16]
    uiEventCount : uint

    // Group 2: Entity snapshots (step-start, up to 512 entities)
    entities : WorldEntitySnapshot[512]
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
    faultCode : uint // 0=Ok, 1=InvalidArgument, 2=OutOfRange, 3=NotFound, 4=InvalidState, 5=IncompatibleContent, 6=OutOfCapacity
    faultMessage : string

    spawns : WorldSpawnCmd[512]
    spawnCount : uint

    destroys : WorldDestroyCmd[512]
    destroyCount : uint

    parents : WorldParentCmd[256]
    parentCount : uint

    transforms : WorldTransformCmd[512]
    transformCount : uint

    props : WorldPropsCmd[512]
    propCount : uint

    sprites : WorldSpriteCmd[512]
    spriteCount : uint

    cameras : WorldCameraCmd[16]
    cameraCount : uint

    vfxEvents : WorldVfxCmd[64]
    vfxCount : uint

    fieldWrites : WorldFieldWriteCmd[64]
    fieldWriteCount : uint

    uiBinds : WorldUiBindCmd[64]
    uiBindCount : uint

    uiWindows : WorldUiWindowCmd[16]
    uiWindowCount : uint

    localeSwitches : string[8]
    localeSwitchCount : uint

    lifecycleCmds : WorldLifecycleCmd[8]
    lifecycleCmdCount : uint
}

def private latch_world_fault(var world : Runtime2DWorldCtx; code : uint; msg : string) {
    if (world.errorLatched == 0) {
        world.errorLatched = 1
        world.faultCode = code
        world.faultMessage = msg
    }
}

def private record_world_op(var world : Runtime2DWorldCtx; opKind : uint; payloadIdx : uint) : bool {
    if (world.cmdOverflow != 0 || world.opCount >= 2048u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT world command buffer overflow")
        return false
    }
    let idx = int(world.opCount)
    world.opKinds[idx] = opKind
    world.opIndices[idx] = payloadIdx
    world.opCount = world.opCount + 1u
    return true
}

// --- Group 1: StepInfo, Input, Pointers, UI Events, RNG ---

def public world_key(world : Runtime2DWorldCtx) : uint64 { return world.worldKey }
def public world_sim_tick(world : Runtime2DWorldCtx) : uint64 { return world.simTick }
def public world_fixed_dt(world : Runtime2DWorldCtx) : float { return float(world.fixedDt) }
def public world_level_id(world : Runtime2DWorldCtx) : uint { return world.levelId }
def public world_script_version(world : Runtime2DWorldCtx) : uint { return world.scriptVersion }
def public world_is_reset_phase(world : Runtime2DWorldCtx) : bool { return world.isResetPhase != 0 }
def public world_is_paused(world : Runtime2DWorldCtx) : bool { return world.paused != 0 }
def public world_viewport_width(world : Runtime2DWorldCtx) : uint { return world.viewportWidth }
def public world_viewport_height(world : Runtime2DWorldCtx) : uint { return world.viewportHeight }
def public world_dpr(world : Runtime2DWorldCtx) : float { return world.dpr }

def private find_action_slot(world : Runtime2DWorldCtx; actionId : uint64) : int {
    let n = world.actionCount < 32u ? int(world.actionCount) : 32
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
    if (index < world.uiEventCount && index < 16u) {
        return true
    }
    latch_world_fault(world, 2u, "ui action event index out of range")
    return false
}

def public ui_action_event_count(world : Runtime2DWorldCtx) : uint { return world.uiEventCount }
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
    let n = world.entityCount < 512u ? int(world.entityCount) : 512
    for (i in range(n)) {
        if (world.entities[i].uuidHigh == uuidHi && world.entities[i].uuidLow == uuidLo) {
            return i
        }
    }
    return -1
}

def private check_entity_index(var world : Runtime2DWorldCtx; index : uint) : bool {
    if (index < world.entityCount && index < 512u) {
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

def public queue_spawn_entity(var world : Runtime2DWorldCtx; uuidHi : uint64; uuidLo : uint64;
                              parentHi : uint64; parentLo : uint64; kind : uint; flags : uint;
                              x : float; y : float; rotRad : float; scaleX : float; scaleY : float;
                              width : float; height : float; hp : int) : bool {
    if (world.spawnCount >= 512u) {
        world.cmdOverflow = 1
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
    if (world.destroyCount >= 512u) {
        world.cmdOverflow = 1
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
    if (world.parentCount >= 256u) {
        world.cmdOverflow = 1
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
    if (world.transformCount >= 512u) {
        world.cmdOverflow = 1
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
    if (world.propCount >= 512u) {
        world.cmdOverflow = 1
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
    if (world.spriteCount >= 512u) {
        world.cmdOverflow = 1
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
    if (world.spriteCount >= 512u) {
        world.cmdOverflow = 1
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
    if (world.cameraCount >= 16u) {
        world.cmdOverflow = 1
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
    world.cameraCount = idx + 1u
    return record_world_op(world, 7u, idx)
}

def public stage_vfx_event(var world : Runtime2DWorldCtx; effectAssetId : uint64; attachHi : uint64; attachLo : uint64;
                           x : float; y : float; dirX : float; dirY : float; burstCount : uint;
                           tintRgba : uint; scale : float) : bool {
    if (world.vfxCount >= 64u) {
        world.cmdOverflow = 1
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
                                     i64Val : int64; f64Val : double; boolVal : int) {
    let existing = find_world_field(world, fieldId)
    if (existing >= 0) {
        world.fieldKinds[existing] = kind
        world.fieldI64[existing] = i64Val
        world.fieldF64[existing] = f64Val
        world.fieldBool[existing] = boolVal
        return
    }
    if (world.fieldCount < 16u) {
        let idx = int(world.fieldCount)
        world.fieldIds[idx] = fieldId
        world.fieldKinds[idx] = kind
        world.fieldI64[idx] = i64Val
        world.fieldF64[idx] = f64Val
        world.fieldBool[idx] = boolVal
        world.fieldCount = world.fieldCount + 1u
    }
}

def public write_field_i64(var world : Runtime2DWorldCtx; typeGuid : uint64; stableFieldId : uint64; value : int64) : bool {
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_world_fault(world, 5u, "script field typeGuid mismatch")
        return false
    }
    if (world.fieldWriteCount >= 64u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT field write capacity exceeded")
        return false
    }
    mirror_world_field_write(world, stableFieldId, 0u, value, 0.0lf, 0)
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
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_world_fault(world, 5u, "script field typeGuid mismatch")
        return false
    }
    if (world.fieldWriteCount >= 64u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT field write capacity exceeded")
        return false
    }
    mirror_world_field_write(world, stableFieldId, 1u, 0l, value, 0)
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
    if (typeGuid == 0ul || typeGuid != world.scriptTypeGuid || stableFieldId == 0ul) {
        latch_world_fault(world, 5u, "script field typeGuid mismatch")
        return false
    }
    if (world.fieldWriteCount >= 64u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT field write capacity exceeded")
        return false
    }
    let bv = value ? 1 : 0
    mirror_world_field_write(world, stableFieldId, 2u, 0l, 0.0lf, bv)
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
    if (world.uiBindCount >= 64u) {
        world.cmdOverflow = 1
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
    if (world.uiBindCount >= 64u) {
        world.cmdOverflow = 1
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
    if (world.uiBindCount >= 64u) {
        world.cmdOverflow = 1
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
    if (world.uiBindCount >= 64u) {
        world.cmdOverflow = 1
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
    if (world.uiWindowCount >= 16u) {
        world.cmdOverflow = 1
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
    if (world.uiWindowCount >= 16u) {
        world.cmdOverflow = 1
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
    if (world.uiWindowCount >= 16u) {
        world.cmdOverflow = 1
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
    if (world.uiWindowCount >= 16u) {
        world.cmdOverflow = 1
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
    if (world.localeSwitchCount >= 8u) {
        world.cmdOverflow = 1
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
    if (world.isResetPhase != 0) {
        latch_world_fault(world, 4u, "lifecycle switch forbidden inside ResetCandidate")
        return false
    }
    if (world.lifecycleCmdCount >= 8u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT lifecycle command capacity exceeded")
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
    if (world.isResetPhase != 0) {
        latch_world_fault(world, 4u, "lifecycle restart forbidden inside ResetCandidate")
        return false
    }
    if (world.lifecycleCmdCount >= 8u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT lifecycle command capacity exceeded")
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
    if (world.lifecycleCmdCount >= 8u) {
        world.cmdOverflow = 1
        latch_world_fault(world, 6u, "NanoAOT lifecycle command capacity exceeded")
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
