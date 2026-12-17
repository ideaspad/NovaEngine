options gen2
module nova_runtime2d shared public

// Standalone Nano AOT runtime-2d script contract (zero compiler frontend).
// Field order and alignment are layout-identical on x86_64 host and wasm32 target.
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
