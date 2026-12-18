// Isolated private daScript 0.6.6 bridge TU per ADR-0012.
// No daScript or STL type escapes this translation unit; public interface is pure Foundation.
// Implements both the unified G13/G14 IScriptWorldContext bridge (5 core primitive groups)
// and legacy Runtime2DStepCtx compatibility during transition.

#include "script_host_2d.hpp"
#include "script_world_api.hpp"
#include "../modules/dascript/dascript_runtime_lease.hpp"

#include <new>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <daScript/ast/ast_handle.h>
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>

namespace nova::runtime2d::detail {

// All references to a step or reset share the same candidate state, including failure latches.
struct ScriptFields {
    ScriptFieldKV entries[kMaxScriptFields]{};
    uint32_t count = 0u;
    bool overflow = false;
    bool schemaViolation = false;
    uint64_t invalidFieldId = 0u;
};

struct ScriptStepCtx {
    uint64_t simTick = 0u;
    float moveX = 0.0f;
    float moveY = 0.0f;
    bool jumpPressed = false;
    bool primaryPressed = false;
    bool secondaryPressed = false;
    bool uiActionClicked = false;
    uint32_t levelId = 1u;

    ScriptFields* fields = nullptr;
    const ScriptFieldSchemaDesc* schema = nullptr;
    ScriptTickOutput* out = nullptr;
};

// Borrowed per-call bridge adapter over IScriptWorldContext.
// Never exposes render-graph handles, RHI device queues, or raw engine pointers to scripts.
// Kept compact (< 512 B) so WASM 64 KiB stack budget is never threatened; string returns
// allocate directly into daScript's per-call stringHeap (reclaimed by InvocationCleanup).
struct ScriptWorldBridgeCtx {
    IScriptWorldContext* world = nullptr;
    ScriptStepInfo stepInfo{};

    bool hasCachedAction = false;
    uint64_t cachedActionId = 0u;
    ScriptActionState cachedAction{};

    bool hasCachedPointer = false;
    uint32_t cachedPointerIndex = 0u;
    ScriptPointerState cachedPointer{};

    bool hasCachedUiEvent = false;
    uint32_t cachedUiEventIndex = 0u;
    ScriptUiActionEvent cachedUiEvent{};

    bool hasCachedEntity = false;
    uint32_t cachedEntityIndex = 0u;
    ScriptEntitySnapshot cachedEntity{};
};

} // namespace nova::runtime2d::detail

MAKE_TYPE_FACTORY(Runtime2DStepCtx, nova::runtime2d::detail::ScriptStepCtx);
MAKE_TYPE_FACTORY(Runtime2DWorldCtx, nova::runtime2d::detail::ScriptWorldBridgeCtx);

namespace {

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::runtime2d::detail;

constexpr size_t kMaxScriptSourceBytes = 1024u * 1024u;
constexpr size_t kMaxModuleNameBytes = 120u;

void CopyBoundedUtf8(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t len = strlen(src);
    size_t n = len < (cap - 1u) ? len : (cap - 1u);
    while (n > 0u && n < len && (static_cast<unsigned char>(src[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    if (n > 0u) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

void CopyBoundedView(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src.Data() == nullptr || src.Size() == 0u) {
        dst[0] = '\0';
        return;
    }
    size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    while (n > 0u && n < src.Size() && (static_cast<unsigned char>(src.Data()[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    if (n > 0u) {
        memcpy(dst, src.Data(), n);
    }
    dst[n] = '\0';
}

[[nodiscard]] StringView SafeView(const char* text) noexcept {
    return text != nullptr ? StringView(text, strlen(text)) : StringView();
}

[[nodiscard]] char* AllocDasString(das::Context* dasCtx, das::LineInfoArg* at, StringView view) {
    if (dasCtx == nullptr || view.Data() == nullptr || view.Size() == 0u) {
        return nullptr;
    }
    constexpr size_t kMaxReturnedStringBytes = 64u * 1024u;
    size_t n = view.Size() <= kMaxReturnedStringBytes ? view.Size() : kMaxReturnedStringBytes;
    while (n > 0u && n < view.Size() && (static_cast<unsigned char>(view.Data()[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    return dasCtx->allocateString(view.Data(), static_cast<uint32_t>(n), at);
}

[[nodiscard]] char* AllocDasCStr(das::Context* dasCtx, das::LineInfoArg* at, const char* text) {
    return text != nullptr ? AllocDasString(dasCtx, at, StringView(text, strlen(text))) : nullptr;
}

[[nodiscard]] const ScriptFieldDesc* FindSchemaField(const ScriptFieldSchemaDesc& schema, uint64_t id) noexcept {
    const uint32_t n = schema.fieldCount <= kMaxScriptFields ? schema.fieldCount : kMaxScriptFields;
    for (uint32_t i = 0u; i < n; ++i) {
        if (schema.fields[i].stableFieldId == id) {
            return &schema.fields[i];
        }
    }
    return nullptr;
}

[[nodiscard]] bool IsSchemaTombstone(const ScriptFieldSchemaDesc& schema, uint64_t id) noexcept {
    if (id == 0u) {
        return false;
    }
    const uint32_t n = schema.tombstoneCount <= kMaxScriptTombstones ? schema.tombstoneCount : kMaxScriptTombstones;
    for (uint32_t i = 0u; i < n; ++i) {
        if (schema.tombstoneFieldIds[i] == id) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] Error MakeScriptError(ErrorCode code, const char* message, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Runtime2D.Script"), StringView(message), pos};
}

[[nodiscard]] Result<void> ValidateSchemaDesc(const ScriptFieldSchemaDesc& schema, char* diag, size_t diagCap) noexcept {
    auto fail = [&](ErrorCode code, const char* msg, uint32_t pos) noexcept {
        CopyBoundedUtf8(diag, diagCap, msg);
        return Result<void>::Failure(MakeScriptError(code, msg, pos));
    };
    if (schema.typeGuid == 0u) {
        return fail(ErrorCode::InvalidArgument, "script field schema missing non-zero TypeGUID", 20u);
    }
    if (schema.fieldCount > kMaxScriptFields) {
        return fail(ErrorCode::OutOfCapacity, "script field schema exceeds 16-field limit", 17u);
    }
    if (schema.tombstoneCount > kMaxScriptTombstones) {
        return fail(ErrorCode::OutOfCapacity, "script field schema tombstone count exceeded", 21u);
    }
    for (uint32_t i = 0u; i < schema.tombstoneCount; ++i) {
        const uint64_t tomb = schema.tombstoneFieldIds[i];
        if (tomb == 0u) {
            return fail(ErrorCode::InvalidArgument, "script field schema has zero tombstoneFieldId", 22u);
        }
        for (uint32_t j = 0u; j < i; ++j) {
            if (schema.tombstoneFieldIds[j] == tomb) {
                return fail(ErrorCode::AlreadyExists, "duplicate tombstoneFieldId in script field schema", 23u);
            }
        }
    }
    for (uint32_t i = 0u; i < schema.fieldCount; ++i) {
        const ScriptFieldDesc& f = schema.fields[i];
        if (f.stableFieldId == 0u) {
            return fail(ErrorCode::InvalidArgument, "script field schema has zero stableFieldId", 24u);
        }
        if ((f.flags & ScriptFieldTransient) != 0u && (f.flags & ScriptFieldSave) != 0u) {
            return fail(ErrorCode::InvalidArgument, "script field combines Transient and Save", 25u);
        }
        if (IsSchemaTombstone(schema, f.stableFieldId)) {
            return fail(ErrorCode::IncompatibleContent, "script field schema reuses tombstoneFieldId", 26u);
        }
        for (uint32_t j = 0u; j < i; ++j) {
            if (schema.fields[j].stableFieldId == f.stableFieldId) {
                return fail(ErrorCode::AlreadyExists, "duplicate stableFieldId in script field schema", 27u);
            }
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> CheckSchemaTransition(const ScriptFieldSchemaDesc& current,
                                                 const ScriptFieldSchemaDesc& candidate,
                                                 char* diag, size_t diagCap) noexcept {
    auto fail = [&](ErrorCode code, const char* msg, uint32_t pos) noexcept {
        CopyBoundedUtf8(diag, diagCap, msg);
        return Result<void>::Failure(MakeScriptError(code, msg, pos));
    };
    Result<void> valid = ValidateSchemaDesc(candidate, diag, diagCap);
    if (valid.IsErr()) {
        return valid;
    }
    if (current.typeGuid != candidate.typeGuid) {
        return fail(ErrorCode::IncompatibleContent,
                    "conflicting TypeGUID for ScriptFieldKV[16] array", 28u);
    }
    for (uint32_t i = 0u; i < current.tombstoneCount; ++i) {
        const uint64_t tomb = current.tombstoneFieldIds[i];
        if (FindSchemaField(candidate, tomb) != nullptr) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema reuses tombstoneFieldId", 29u);
        }
        if (!IsSchemaTombstone(candidate, tomb)) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema dropped tombstoneFieldId", 30u);
        }
    }
    for (uint32_t i = 0u; i < current.fieldCount; ++i) {
        const ScriptFieldDesc& oldField = current.fields[i];
        const ScriptFieldDesc* nextField = FindSchemaField(candidate, oldField.stableFieldId);
        if (nextField == nullptr) {
            continue;
        }
        if (oldField.exactTypeGuid != nextField->exactTypeGuid) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema changed exactTypeGuid for stableFieldId", 31u);
        }
        if ((oldField.flags & ScriptFieldSave) != 0u && (nextField->flags & ScriptFieldSave) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Save contract flag", 32u);
        }
        if ((oldField.flags & ScriptFieldObserve) != 0u && (nextField->flags & ScriptFieldObserve) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Observe contract flag", 33u);
        }
    }
    return Result<void>::Success();
}

// ============================================================================
// Legacy Runtime2DStepCtx bindings (retained during G13 -> G14 transition)
// ============================================================================

int64_t GetField(ScriptStepCtx& ctx, int64_t fieldId, int64_t defaultValue) {
    if (ctx.fields == nullptr) {
        return defaultValue;
    }
    const uint64_t id = static_cast<uint64_t>(fieldId);
    if (ctx.schema != nullptr) {
        if (IsSchemaTombstone(*ctx.schema, id) || FindSchemaField(*ctx.schema, id) == nullptr) {
            if (!ctx.fields->schemaViolation) {
                ctx.fields->schemaViolation = true;
                ctx.fields->invalidFieldId = id;
            }
            return defaultValue;
        }
    }
    const uint32_t n = ctx.fields->count <= kMaxScriptFields ? ctx.fields->count : kMaxScriptFields;
    for (uint32_t i = 0u; i < n; ++i) {
        if (ctx.fields->entries[i].fieldId == id) {
            return ctx.fields->entries[i].value;
        }
    }
    if (ctx.schema != nullptr) {
        if (const ScriptFieldDesc* desc = FindSchemaField(*ctx.schema, id)) {
            return desc->defaultValue;
        }
    }
    return defaultValue;
}

void SetField(ScriptStepCtx& ctx, int64_t fieldId, int64_t value) {
    if (ctx.fields == nullptr || ctx.fields->overflow || ctx.fields->schemaViolation) {
        return;
    }
    const uint64_t id = static_cast<uint64_t>(fieldId);
    if (ctx.schema != nullptr) {
        const ScriptFieldDesc* desc = FindSchemaField(*ctx.schema, id);
        if (IsSchemaTombstone(*ctx.schema, id) || desc == nullptr || (desc->flags & ScriptFieldWritable) == 0u) {
            ctx.fields->schemaViolation = true;
            ctx.fields->invalidFieldId = id;
            return;
        }
    }
    const uint32_t n = ctx.fields->count <= kMaxScriptFields ? ctx.fields->count : kMaxScriptFields;
    for (uint32_t i = 0u; i < n; ++i) {
        if (ctx.fields->entries[i].fieldId == id) {
            ctx.fields->entries[i].value = value;
            return;
        }
    }
    if (ctx.fields->count >= kMaxScriptFields) {
        ctx.fields->overflow = true;
        return;
    }
    ctx.fields->entries[ctx.fields->count++] = ScriptFieldKV{id, value};
}

void AddScore(ScriptStepCtx& ctx, int32_t delta) {
    if (ctx.out != nullptr) {
        ctx.out->scoreDelta += delta;
    }
}

void AddProgress(ScriptStepCtx& ctx, int32_t delta) {
    if (ctx.out != nullptr) {
        ctx.out->progressDelta += delta;
    }
}

void SetSpeedMultiplier(ScriptStepCtx& ctx, float mult) {
    if (ctx.out != nullptr && mult > 0.0f && mult <= 10.0f) {
        ctx.out->speedMultiplier = mult;
    }
}

void RequestNextLevel(ScriptStepCtx& ctx) {
    if (ctx.out != nullptr) {
        ctx.out->requestLevelAdvance = true;
    }
}

void SetStatus(ScriptStepCtx& ctx, const char* text) {
    if (ctx.out != nullptr) {
        CopyBoundedUtf8(ctx.out->statusUtf8, sizeof(ctx.out->statusUtf8), text);
        ctx.out->statusUpdated = true;
    }
}

int64_t GetSimTick(const ScriptStepCtx& ctx) { return static_cast<int64_t>(ctx.simTick); }
int32_t GetLevelId(const ScriptStepCtx& ctx) { return static_cast<int32_t>(ctx.levelId); }
float GetMoveX(const ScriptStepCtx& ctx) { return ctx.moveX; }
float GetMoveY(const ScriptStepCtx& ctx) { return ctx.moveY; }
bool IsJumpPressed(const ScriptStepCtx& ctx) { return ctx.jumpPressed; }
bool IsPrimaryPressed(const ScriptStepCtx& ctx) { return ctx.primaryPressed; }
bool IsSecondaryPressed(const ScriptStepCtx& ctx) { return ctx.secondaryPressed; }
bool IsUiActionClicked(const ScriptStepCtx& ctx) { return ctx.uiActionClicked; }

// ============================================================================
// Unified G13/G14 IScriptWorldContext bindings (5 core primitive groups)
// ============================================================================

const ScriptActionState* ResolveCachedAction(ScriptWorldBridgeCtx& ctx, uint64_t actionId) noexcept {
    if (ctx.world == nullptr) {
        return nullptr;
    }
    if (ctx.hasCachedAction && ctx.cachedActionId == actionId) {
        return &ctx.cachedAction;
    }
    Result<ScriptActionState> res = ctx.world->ReadAction(actionId);
    if (res.IsErr()) {
        return nullptr;
    }
    ctx.cachedActionId = actionId;
    ctx.cachedAction = res.Value();
    ctx.hasCachedAction = true;
    return &ctx.cachedAction;
}

const ScriptPointerState* ResolveCachedPointer(ScriptWorldBridgeCtx& ctx, uint32_t index) noexcept {
    if (ctx.world == nullptr) {
        return nullptr;
    }
    if (ctx.hasCachedPointer && ctx.cachedPointerIndex == index) {
        return &ctx.cachedPointer;
    }
    Result<ScriptPointerState> res = ctx.world->ReadPointer(index);
    if (res.IsErr()) {
        return nullptr;
    }
    ctx.cachedPointerIndex = index;
    ctx.cachedPointer = res.Value();
    ctx.hasCachedPointer = true;
    return &ctx.cachedPointer;
}

const ScriptUiActionEvent* ResolveCachedUiEvent(ScriptWorldBridgeCtx& ctx, uint32_t index) noexcept {
    if (ctx.world == nullptr) {
        return nullptr;
    }
    if (ctx.hasCachedUiEvent && ctx.cachedUiEventIndex == index) {
        return &ctx.cachedUiEvent;
    }
    Result<ScriptUiActionEvent> res = ctx.world->ReadUiActionEvent(index);
    if (res.IsErr()) {
        return nullptr;
    }
    ctx.cachedUiEventIndex = index;
    ctx.cachedUiEvent = res.Value();
    ctx.hasCachedUiEvent = true;
    return &ctx.cachedUiEvent;
}

const ScriptEntitySnapshot* ResolveCachedEntity(ScriptWorldBridgeCtx& ctx, uint32_t index) noexcept {
    if (ctx.world == nullptr) {
        return nullptr;
    }
    if (ctx.hasCachedEntity && ctx.cachedEntityIndex == index) {
        return &ctx.cachedEntity;
    }
    Result<ScriptEntitySnapshot> res = ctx.world->ReadEntityAt(index);
    if (res.IsErr()) {
        return nullptr;
    }
    ctx.cachedEntityIndex = index;
    ctx.cachedEntity = res.Value();
    ctx.hasCachedEntity = true;
    return &ctx.cachedEntity;
}

// --- Group 1: Step, Input Actions, Pointers, UI Action Events & Candidate RNG ---
uint64_t WorldKeyFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.worldKey; }
uint64_t WorldSimTickFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.simTick; }
float WorldFixedDtFn(const ScriptWorldBridgeCtx& ctx) { return static_cast<float>(ctx.stepInfo.fixedDt); }
uint32_t WorldLevelIdFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.levelId; }
uint32_t WorldScriptVersionFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.scriptVersion; }
bool WorldIsResetPhaseFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.phase == ScriptCallPhase::ResetCandidate; }
bool WorldIsPausedFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.paused; }
uint32_t WorldViewportWidthFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.viewportWidth; }
uint32_t WorldViewportHeightFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.viewportHeight; }
float WorldDprFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.dpr; }

float ReadActionXFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    const ScriptActionState* st = ResolveCachedAction(ctx, actionId);
    return st != nullptr ? st->x : 0.0f;
}
float ReadActionYFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    const ScriptActionState* st = ResolveCachedAction(ctx, actionId);
    return st != nullptr ? st->y : 0.0f;
}
bool ReadActionHeldFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    const ScriptActionState* st = ResolveCachedAction(ctx, actionId);
    return st != nullptr && st->held;
}
bool ReadActionJustPressedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    const ScriptActionState* st = ResolveCachedAction(ctx, actionId);
    return st != nullptr && st->justPressed;
}
bool ReadActionJustReleasedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    const ScriptActionState* st = ResolveCachedAction(ctx, actionId);
    return st != nullptr && st->justReleased;
}
bool ReadActionBufferedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    const ScriptActionState* st = ResolveCachedAction(ctx, actionId);
    return st != nullptr && st->buffered;
}
bool IsKeyHeldFn(ScriptWorldBridgeCtx& ctx, uint32_t keyCode) {
    if (ctx.world == nullptr) {
        return false;
    }
    Result<bool> res = ctx.world->IsKeyHeld(keyCode);
    return res.IsOk() && res.Value();
}

uint32_t ActivePointerCountFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->ActivePointerCount() : 0u;
}
uint64_t PointerIdFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->pointerId : 0u;
}
float PointerLogicalXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->logicalX : 0.0f;
}
float PointerLogicalYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->logicalY : 0.0f;
}
float PointerWorldXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->worldX : 0.0f;
}
float PointerWorldYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->worldY : 0.0f;
}
float PointerWheelXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->wheelDeltaX : 0.0f;
}
float PointerWheelYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr ? p->wheelDeltaY : 0.0f;
}
bool PointerPrimaryDownFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->primaryDown;
}
bool PointerPrimaryJustPressedFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->primaryJustPressed;
}
bool PointerSecondaryDownFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->secondaryDown;
}
bool PointerSecondaryJustPressedFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->secondaryJustPressed;
}
bool PointerMiddleDownFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->middleDown;
}
bool PointerHoveredFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->hovered;
}
bool PointerIsTouchFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->isTouch;
}
bool PointerActiveFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptPointerState* p = ResolveCachedPointer(ctx, index);
    return p != nullptr && p->active;
}

uint32_t UiActionEventCountFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->UiActionEventCount() : 0u;
}
uint32_t UiActionEventIdFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptUiActionEvent* ev = ResolveCachedUiEvent(ctx, index);
    return ev != nullptr ? ev->actionId : 0u;
}
char* UiActionEventWindowFn(ScriptWorldBridgeCtx& ctx, uint32_t index, das::Context* dasCtx, das::LineInfoArg* at) {
    const ScriptUiActionEvent* ev = ResolveCachedUiEvent(ctx, index);
    return ev != nullptr ? AllocDasCStr(dasCtx, at, ev->windowId) : nullptr;
}
char* UiActionEventNameFn(ScriptWorldBridgeCtx& ctx, uint32_t index, das::Context* dasCtx, das::LineInfoArg* at) {
    const ScriptUiActionEvent* ev = ResolveCachedUiEvent(ctx, index);
    return ev != nullptr ? AllocDasCStr(dasCtx, at, ev->actionName) : nullptr;
}
char* UiActionEventSourceFn(ScriptWorldBridgeCtx& ctx, uint32_t index, das::Context* dasCtx, das::LineInfoArg* at) {
    const ScriptUiActionEvent* ev = ResolveCachedUiEvent(ctx, index);
    return ev != nullptr ? AllocDasCStr(dasCtx, at, ev->sourceId) : nullptr;
}
char* UiActionEventArgFn(ScriptWorldBridgeCtx& ctx, uint32_t index, das::Context* dasCtx, das::LineInfoArg* at) {
    const ScriptUiActionEvent* ev = ResolveCachedUiEvent(ctx, index);
    return ev != nullptr ? AllocDasCStr(dasCtx, at, ev->argUtf8) : nullptr;
}

uint32_t NextRandomU32Fn(ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    Result<uint32_t> res = ctx.world->NextRandomU32();
    return res.IsOk() ? res.Value() : 0u;
}
float NextRandomFloat01Fn(ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr) {
        return 0.0f;
    }
    Result<float> res = ctx.world->NextRandomFloat01();
    return res.IsOk() ? res.Value() : 0.0f;
}
uint64_t CurrentRngStateFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->CurrentRngState() : 0u;
}

// --- Group 2: Scene & Entities ---
uint32_t EntityCountFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->EntityCount() : 0u;
}
uint32_t EntityCapacityFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->EntityCapacity() : 0u;
}
int32_t FindEntityIndexByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo) {
    if (ctx.world == nullptr) {
        return -1;
    }
    const ScriptEntityUuid target{uuidHi, uuidLo};
    if (!target.IsValid()) {
        // Zero UUID is an invalid query and latches ErrorLatch() via IScriptWorldContext.
        (void)ctx.world->FindEntityByUuid(target);
        return -1;
    }
    if (ctx.hasCachedEntity && ctx.cachedEntity.uuid == target) {
        return static_cast<int32_t>(ctx.cachedEntityIndex);
    }
    const uint32_t count = ctx.world->EntityCount();
    for (uint32_t i = 0u; i < count; ++i) {
        Result<ScriptEntitySnapshot> snap = ctx.world->ReadEntityAt(i);
        if (snap.IsOk() && snap.Value().uuid == target) {
            ctx.cachedEntityIndex = i;
            ctx.cachedEntity = snap.Value();
            ctx.hasCachedEntity = true;
            return static_cast<int32_t>(i);
        }
    }
    // Valid non-zero UUID miss returns -1 without latching ErrorLatch().
    return -1;
}

uint64_t EntityUuidHiFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->uuid.high : 0u;
}
uint64_t EntityUuidLoFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->uuid.low : 0u;
}
uint64_t EntityParentUuidHiFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->parentUuid.high : 0u;
}
uint64_t EntityParentUuidLoFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->parentUuid.low : 0u;
}
uint32_t EntityKindFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->kind : 0u;
}
uint32_t EntityFlagsFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->flags : 0u;
}
float EntityLocalXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->local.x : 0.0f;
}
float EntityLocalYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->local.y : 0.0f;
}
float EntityLocalRotationFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->local.rotation : 0.0f;
}
float EntityLocalScaleXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->local.scaleX : 1.0f;
}
float EntityLocalScaleYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->local.scaleY : 1.0f;
}
float EntityWorldXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->world.x : 0.0f;
}
float EntityWorldYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->world.y : 0.0f;
}
float EntityWorldRotationFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->world.rotation : 0.0f;
}
float EntityVxFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->vx : 0.0f;
}
float EntityVyFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->vy : 0.0f;
}
float EntityWidthFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->width : 0.0f;
}
float EntityHeightFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->height : 0.0f;
}
int32_t EntityHpFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->hp : 0;
}
int64_t EntityCustomFn(ScriptWorldBridgeCtx& ctx, uint32_t index, uint32_t slot) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return (e != nullptr && slot < 4u) ? e->custom[slot] : 0;
}
bool EntityAliveFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr && e->alive;
}

bool QueueSpawnEntityFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t parentHi,
                        uint64_t parentLo, uint32_t kind, uint32_t flags, float x, float y, float rotRad,
                        float scaleX, float scaleY, float width, float height, int32_t hp) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptSpawnEntityDesc desc{};
    desc.uuid = ScriptEntityUuid{uuidHi, uuidLo};
    desc.parentUuid = ScriptEntityUuid{parentHi, parentLo};
    desc.kind = kind;
    desc.flags = flags;
    desc.local = ScriptTransform2D{x, y, rotRad, scaleX, scaleY};
    desc.width = width;
    desc.height = height;
    desc.hp = hp;
    return ctx.world->QueueSpawnEntity(desc).IsOk();
}
bool QueueDestroyEntityByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo) {
    return ctx.world != nullptr && ctx.world->QueueDestroyEntityByUuid(ScriptEntityUuid{uuidHi, uuidLo}).IsOk();
}
bool QueueSetParentByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t childHi, uint64_t childLo,
                            uint64_t parentHi, uint64_t parentLo) {
    return ctx.world != nullptr &&
           ctx.world->QueueSetParentByUuid(ScriptEntityUuid{childHi, childLo},
                                           ScriptEntityUuid{parentHi, parentLo}).IsOk();
}
bool QueueSetLocalTransformByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                    float x, float y, float rotRad, float scaleX, float scaleY) {
    return ctx.world != nullptr &&
           ctx.world->QueueSetLocalTransformByUuid(ScriptEntityUuid{uuidHi, uuidLo},
                                                   ScriptTransform2D{x, y, rotRad, scaleX, scaleY}).IsOk();
}
bool QueueSetEntityPropsByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                 uint32_t kind, uint32_t flags, float vx, float vy, float width, float height,
                                 int32_t hp, int64_t c0, int64_t c1, int64_t c2, int64_t c3) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptEntityPropsPatch patch{};
    patch.kind = kind;
    patch.flags = flags;
    patch.vx = vx;
    patch.vy = vy;
    patch.width = width;
    patch.height = height;
    patch.hp = hp;
    patch.custom[0] = c0;
    patch.custom[1] = c1;
    patch.custom[2] = c2;
    patch.custom[3] = c3;
    return ctx.world->QueueSetEntityPropsByUuid(ScriptEntityUuid{uuidHi, uuidLo}, patch).IsOk();
}

// --- Group 3: Presentation & Feedback ---
[[nodiscard]] bool DecodeShapeKind(int32_t raw, ScriptShapeKind& out) noexcept {
    if (raw == 0) {
        out = ScriptShapeKind::Sprite;
        return true;
    }
    if (raw == 1) {
        out = ScriptShapeKind::SdfRect;
        return true;
    }
    return false;
}

[[nodiscard]] bool DecodeBlendMode(int32_t raw, ScriptBlendMode& out) noexcept {
    switch (raw) {
        case 0: out = ScriptBlendMode::Alpha; return true;
        case 1: out = ScriptBlendMode::Opaque; return true;
        case 2: out = ScriptBlendMode::Additive; return true;
        case 3: out = ScriptBlendMode::PremultipliedAlpha; return true;
        case 4: out = ScriptBlendMode::Multiply; return true;
        default: return false;
    }
}

[[nodiscard]] bool DecodeSamplerMode(int32_t raw, ScriptSamplerMode& out) noexcept {
    if (raw == 0) {
        out = ScriptSamplerMode::Linear;
        return true;
    }
    if (raw == 1) {
        out = ScriptSamplerMode::Nearest;
        return true;
    }
    return false;
}

[[nodiscard]] bool DecodeUiLayerMode(int32_t raw, UiLayerMode& out) noexcept {
    switch (raw) {
        case 0: out = UiLayerMode::Overlay; return true;
        case 1: out = UiLayerMode::Modal; return true;
        case 2: out = UiLayerMode::Exclusive; return true;
        default: return false;
    }
}

bool StageSpriteVisualByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                               uint64_t textureAssetId, uint32_t atlasTileIndex, uint32_t colorRgba,
                               int32_t shapeRaw, int32_t blendRaw, int32_t samplerRaw,
                               float cornerRadius, uint32_t materialSlotId, float zOrder,
                               int32_t sortLayer, bool visible) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptSpriteVisualDesc desc{};
    if (!DecodeShapeKind(shapeRaw, desc.shape) || !DecodeBlendMode(blendRaw, desc.blend) ||
        !DecodeSamplerMode(samplerRaw, desc.sampler)) {
        ctx.world->LatchScriptFault(MakeScriptError(ErrorCode::InvalidArgument, "invalid sprite visual enum"));
        return false;
    }
    desc.textureAssetId = textureAssetId;
    desc.atlasTileIndex = atlasTileIndex;
    desc.useExplicitUv = false;
    desc.colorRgba = colorRgba;
    desc.cornerRadius = cornerRadius;
    desc.materialSlotId = materialSlotId;
    desc.zOrder = zOrder;
    desc.sortLayer = sortLayer;
    desc.visible = visible;
    return ctx.world->StageSpriteVisualByUuid(ScriptEntityUuid{uuidHi, uuidLo}, desc).IsOk();
}

bool StageSpriteUvVisualByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                 uint64_t textureAssetId, float u0, float v0, float u1, float v1,
                                 uint32_t colorRgba, int32_t shapeRaw, int32_t blendRaw, int32_t samplerRaw,
                                 float cornerRadius, uint32_t materialSlotId, float zOrder,
                                 int32_t sortLayer, bool visible) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptSpriteVisualDesc desc{};
    if (!DecodeShapeKind(shapeRaw, desc.shape) || !DecodeBlendMode(blendRaw, desc.blend) ||
        !DecodeSamplerMode(samplerRaw, desc.sampler)) {
        ctx.world->LatchScriptFault(MakeScriptError(ErrorCode::InvalidArgument, "invalid sprite visual enum"));
        return false;
    }
    desc.textureAssetId = textureAssetId;
    desc.u0 = u0;
    desc.v0 = v0;
    desc.u1 = u1;
    desc.v1 = v1;
    desc.useExplicitUv = true;
    desc.colorRgba = colorRgba;
    desc.cornerRadius = cornerRadius;
    desc.materialSlotId = materialSlotId;
    desc.zOrder = zOrder;
    desc.sortLayer = sortLayer;
    desc.visible = visible;
    return ctx.world->StageSpriteVisualByUuid(ScriptEntityUuid{uuidHi, uuidLo}, desc).IsOk();
}

bool StageCameraRequestFn(ScriptWorldBridgeCtx& ctx, float x, float y, float zoom, float rotRad,
                          bool setPos, bool setZoom, bool setRot, bool snapImmediate) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptCameraRequest req{};
    req.x = x;
    req.y = y;
    req.zoom = zoom;
    req.rotation = rotRad;
    req.setPosition = setPos;
    req.setZoom = setZoom;
    req.setRotation = setRot;
    req.snapImmediate = snapImmediate;
    return ctx.world->StageCameraRequest(req).IsOk();
}

bool StageVfxEventFn(ScriptWorldBridgeCtx& ctx, uint64_t effectAssetId, uint64_t attachHi, uint64_t attachLo,
                     float x, float y, float dirX, float dirY, uint32_t burstCount,
                     uint32_t tintRgba, float scale) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptVfxEventRequest ev{};
    ev.effectAssetId = effectAssetId;
    ev.attachEntityUuid = ScriptEntityUuid{attachHi, attachLo};
    ev.x = x;
    ev.y = y;
    ev.dirX = dirX;
    ev.dirY = dirY;
    ev.burstCount = burstCount;
    ev.tintRgba = tintRgba;
    ev.scale = scale;
    return ctx.world->StageVfxEvent(ev).IsOk();
}

// --- Group 4: Persistent Instance Fields & UI / Locale ---
uint64_t ScriptTypeGuidFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->ScriptTypeGuid() : 0u;
}
int64_t ReadFieldI64Fn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, int64_t fallbackValue) {
    if (ctx.world == nullptr) {
        return fallbackValue;
    }
    Result<int64_t> res = ctx.world->ReadFieldI64(typeGuid, stableFieldId, fallbackValue);
    return res.IsOk() ? res.Value() : fallbackValue;
}
bool WriteFieldI64Fn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, int64_t value) {
    return ctx.world != nullptr && ctx.world->WriteFieldI64(typeGuid, stableFieldId, value).IsOk();
}
double ReadFieldF64Fn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, double fallbackValue) {
    if (ctx.world == nullptr) {
        return fallbackValue;
    }
    Result<double> res = ctx.world->ReadFieldF64(typeGuid, stableFieldId, fallbackValue);
    return res.IsOk() ? res.Value() : fallbackValue;
}
bool WriteFieldF64Fn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, double value) {
    return ctx.world != nullptr && ctx.world->WriteFieldF64(typeGuid, stableFieldId, value).IsOk();
}
bool ReadFieldBoolFn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, bool fallbackValue) {
    if (ctx.world == nullptr) {
        return fallbackValue;
    }
    Result<bool> res = ctx.world->ReadFieldBool(typeGuid, stableFieldId, fallbackValue);
    return res.IsOk() ? res.Value() : fallbackValue;
}
bool WriteFieldBoolFn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, bool value) {
    return ctx.world != nullptr && ctx.world->WriteFieldBool(typeGuid, stableFieldId, value).IsOk();
}

bool StageUiBindI32Fn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, int32_t value) {
    return ctx.world != nullptr && ctx.world->StageUiBindInt32(SafeView(modelName), SafeView(fieldName), value).IsOk();
}
bool StageUiBindF32Fn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, float value) {
    return ctx.world != nullptr && ctx.world->StageUiBindFloat32(SafeView(modelName), SafeView(fieldName), value).IsOk();
}
bool StageUiBindBoolFn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, bool value) {
    return ctx.world != nullptr && ctx.world->StageUiBindBool(SafeView(modelName), SafeView(fieldName), value).IsOk();
}
bool StageUiBindTextFn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, const char* utf8Text) {
    return ctx.world != nullptr &&
           ctx.world->StageUiBindText(SafeView(modelName), SafeView(fieldName), SafeView(utf8Text)).IsOk();
}

bool StageUiPushWindowFn(ScriptWorldBridgeCtx& ctx, int32_t layerModeRaw, const char* windowId,
                         const char* rmlAsset, const char* styleAsset, const char* defaultFocusId,
                         const char* backdropId, bool handleBack, bool closeOnBackdrop) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    if (!DecodeUiLayerMode(layerModeRaw, cmd.layerMode)) {
        ctx.world->LatchScriptFault(MakeScriptError(ErrorCode::InvalidArgument, "invalid UI layer mode"));
        return false;
    }
    cmd.kind = ScriptUiWindowCommandKind::Push;
    cmd.windowId = SafeView(windowId);
    cmd.rmlAssetOrContent = SafeView(rmlAsset);
    cmd.styleAssetOrContent = SafeView(styleAsset);
    cmd.defaultFocusElementId = SafeView(defaultFocusId);
    cmd.backdropElementId = SafeView(backdropId);
    cmd.isInlineRml = false;
    cmd.isInlineStyle = false;
    cmd.handleBackAction = handleBack;
    cmd.closeOnBackdropClick = closeOnBackdrop;
    return ctx.world->StageUiWindowCommand(cmd).IsOk();
}
bool StageUiPopWindowFn(ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    cmd.kind = ScriptUiWindowCommandKind::Pop;
    return ctx.world->StageUiWindowCommand(cmd).IsOk();
}
bool StageUiCloseWindowFn(ScriptWorldBridgeCtx& ctx, const char* windowId) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    cmd.kind = ScriptUiWindowCommandKind::Close;
    cmd.windowId = SafeView(windowId);
    return ctx.world->StageUiWindowCommand(cmd).IsOk();
}
bool StageUiPopToWindowFn(ScriptWorldBridgeCtx& ctx, const char* windowId) {
    if (ctx.world == nullptr) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    cmd.kind = ScriptUiWindowCommandKind::PopTo;
    cmd.windowId = SafeView(windowId);
    return ctx.world->StageUiWindowCommand(cmd).IsOk();
}

bool StageLocaleSwitchFn(ScriptWorldBridgeCtx& ctx, const char* localeTag) {
    return ctx.world != nullptr && ctx.world->StageLocaleSwitch(SafeView(localeTag)).IsOk();
}
char* ActiveLocaleTagFn(const ScriptWorldBridgeCtx& ctx, das::Context* dasCtx, das::LineInfoArg* at) {
    return ctx.world != nullptr ? AllocDasString(dasCtx, at, ctx.world->ActiveLocaleTag()) : nullptr;
}
char* ResolveLocalizedTextFn(const ScriptWorldBridgeCtx& ctx, const char* locKey,
                             das::Context* dasCtx, das::LineInfoArg* at) {
    return ctx.world != nullptr ? AllocDasString(dasCtx, at, ctx.world->ResolveLocalizedText(SafeView(locKey))) : nullptr;
}

// --- Group 5: Level & Lifecycle + Error Latch ---
bool RequestLevelSwitchFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLevelId, const char* targetSceneName) {
    return ctx.world != nullptr &&
           ctx.world->RequestLevelSwitch(targetLevelId, SafeView(targetSceneName)).IsOk();
}
bool RequestRestartFn(ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->RequestRestart().IsOk();
}
bool RequestSetPausedFn(ScriptWorldBridgeCtx& ctx, bool paused) {
    return ctx.world != nullptr && ctx.world->RequestSetPaused(paused).IsOk();
}
bool HasPendingLifecycleRequestFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->HasPendingLifecycleRequest();
}
bool HasErrorLatchFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->ErrorLatch().hasError;
}

class Module_NovaRuntime2D final : public das::Module {
public:
    Module_NovaRuntime2D() : das::Module("nova_runtime2d") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        addAnnotation(new das::ManagedStructureAnnotation<ScriptStepCtx, false>("Runtime2DStepCtx", lib));
        addAnnotation(new das::ManagedStructureAnnotation<ScriptWorldBridgeCtx, false>("Runtime2DWorldCtx", lib));

        // Enum constants (1:1 with script_world_api.hpp).
        das::addConstant<int32_t>(*this, "SCRIPT_SHAPE_SPRITE", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_SHAPE_SDF_RECT", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_BLEND_ALPHA", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_BLEND_OPAQUE", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_BLEND_ADDITIVE", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_BLEND_PREMUL", 3);
        das::addConstant<int32_t>(*this, "SCRIPT_BLEND_MULTIPLY", 4);
        das::addConstant<int32_t>(*this, "SCRIPT_SAMPLER_LINEAR", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_SAMPLER_NEAREST", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_LAYER_OVERLAY", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_LAYER_MODAL", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_LAYER_EXCLUSIVE", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_WIN_PUSH", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_WIN_POP", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_WIN_CLOSE", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_UI_WIN_POP_TO", 3);

        const auto mod = das::SideEffects::modifyExternal;
        const auto rd = das::SideEffects::accessExternal;

        // Legacy Runtime2DStepCtx API.
        das::addExtern<DAS_BIND_FUN(GetField)>(*this, lib, "get_field", rd, "GetField");
        das::addExtern<DAS_BIND_FUN(SetField)>(*this, lib, "set_field", mod, "SetField");
        das::addExtern<DAS_BIND_FUN(AddScore)>(*this, lib, "add_score", mod, "AddScore");
        das::addExtern<DAS_BIND_FUN(AddProgress)>(*this, lib, "add_progress", mod, "AddProgress");
        das::addExtern<DAS_BIND_FUN(SetSpeedMultiplier)>(*this, lib, "set_speed_mult", mod, "SetSpeedMultiplier");
        das::addExtern<DAS_BIND_FUN(RequestNextLevel)>(*this, lib, "request_next_level", mod, "RequestNextLevel");
        das::addExtern<DAS_BIND_FUN(SetStatus)>(*this, lib, "set_status", mod, "SetStatus");
        das::addExtern<DAS_BIND_FUN(GetSimTick)>(*this, lib, "sim_tick", rd, "GetSimTick");
        das::addExtern<DAS_BIND_FUN(GetLevelId)>(*this, lib, "level_id", rd, "GetLevelId");
        das::addExtern<DAS_BIND_FUN(GetMoveX)>(*this, lib, "move_x", rd, "GetMoveX");
        das::addExtern<DAS_BIND_FUN(GetMoveY)>(*this, lib, "move_y", rd, "GetMoveY");
        das::addExtern<DAS_BIND_FUN(IsJumpPressed)>(*this, lib, "jump_pressed", rd, "IsJumpPressed");
        das::addExtern<DAS_BIND_FUN(IsPrimaryPressed)>(*this, lib, "primary_pressed", rd, "IsPrimaryPressed");
        das::addExtern<DAS_BIND_FUN(IsSecondaryPressed)>(*this, lib, "secondary_pressed", rd, "IsSecondaryPressed");
        das::addExtern<DAS_BIND_FUN(IsUiActionClicked)>(*this, lib, "ui_action_clicked", rd, "IsUiActionClicked");

        // Group 1: Step, Input Actions, Pointers, UI Action Events & Candidate RNG.
        das::addExtern<DAS_BIND_FUN(WorldKeyFn)>(*this, lib, "world_key", rd, "WorldKeyFn");
        das::addExtern<DAS_BIND_FUN(WorldSimTickFn)>(*this, lib, "world_sim_tick", rd, "WorldSimTickFn");
        das::addExtern<DAS_BIND_FUN(WorldFixedDtFn)>(*this, lib, "world_fixed_dt", rd, "WorldFixedDtFn");
        das::addExtern<DAS_BIND_FUN(WorldLevelIdFn)>(*this, lib, "world_level_id", rd, "WorldLevelIdFn");
        das::addExtern<DAS_BIND_FUN(WorldScriptVersionFn)>(*this, lib, "world_script_version", rd, "WorldScriptVersionFn");
        das::addExtern<DAS_BIND_FUN(WorldIsResetPhaseFn)>(*this, lib, "world_is_reset_phase", rd, "WorldIsResetPhaseFn");
        das::addExtern<DAS_BIND_FUN(WorldIsPausedFn)>(*this, lib, "world_is_paused", rd, "WorldIsPausedFn");
        das::addExtern<DAS_BIND_FUN(WorldViewportWidthFn)>(*this, lib, "world_viewport_width", rd, "WorldViewportWidthFn");
        das::addExtern<DAS_BIND_FUN(WorldViewportHeightFn)>(*this, lib, "world_viewport_height", rd, "WorldViewportHeightFn");
        das::addExtern<DAS_BIND_FUN(WorldDprFn)>(*this, lib, "world_dpr", rd, "WorldDprFn");

        das::addExtern<DAS_BIND_FUN(ReadActionXFn)>(*this, lib, "read_action_x", rd, "ReadActionXFn");
        das::addExtern<DAS_BIND_FUN(ReadActionYFn)>(*this, lib, "read_action_y", rd, "ReadActionYFn");
        das::addExtern<DAS_BIND_FUN(ReadActionHeldFn)>(*this, lib, "read_action_held", rd, "ReadActionHeldFn");
        das::addExtern<DAS_BIND_FUN(ReadActionJustPressedFn)>(*this, lib, "read_action_just_pressed", rd, "ReadActionJustPressedFn");
        das::addExtern<DAS_BIND_FUN(ReadActionJustReleasedFn)>(*this, lib, "read_action_just_released", rd, "ReadActionJustReleasedFn");
        das::addExtern<DAS_BIND_FUN(ReadActionBufferedFn)>(*this, lib, "read_action_buffered", rd, "ReadActionBufferedFn");
        das::addExtern<DAS_BIND_FUN(IsKeyHeldFn)>(*this, lib, "is_key_held", rd, "IsKeyHeldFn");

        das::addExtern<DAS_BIND_FUN(ActivePointerCountFn)>(*this, lib, "active_pointer_count", rd, "ActivePointerCountFn");
        das::addExtern<DAS_BIND_FUN(PointerIdFn)>(*this, lib, "pointer_id", rd, "PointerIdFn");
        das::addExtern<DAS_BIND_FUN(PointerLogicalXFn)>(*this, lib, "pointer_logical_x", rd, "PointerLogicalXFn");
        das::addExtern<DAS_BIND_FUN(PointerLogicalYFn)>(*this, lib, "pointer_logical_y", rd, "PointerLogicalYFn");
        das::addExtern<DAS_BIND_FUN(PointerWorldXFn)>(*this, lib, "pointer_world_x", rd, "PointerWorldXFn");
        das::addExtern<DAS_BIND_FUN(PointerWorldYFn)>(*this, lib, "pointer_world_y", rd, "PointerWorldYFn");
        das::addExtern<DAS_BIND_FUN(PointerWheelXFn)>(*this, lib, "pointer_wheel_x", rd, "PointerWheelXFn");
        das::addExtern<DAS_BIND_FUN(PointerWheelYFn)>(*this, lib, "pointer_wheel_y", rd, "PointerWheelYFn");
        das::addExtern<DAS_BIND_FUN(PointerPrimaryDownFn)>(*this, lib, "pointer_primary_down", rd, "PointerPrimaryDownFn");
        das::addExtern<DAS_BIND_FUN(PointerPrimaryJustPressedFn)>(*this, lib, "pointer_primary_just_pressed", rd, "PointerPrimaryJustPressedFn");
        das::addExtern<DAS_BIND_FUN(PointerSecondaryDownFn)>(*this, lib, "pointer_secondary_down", rd, "PointerSecondaryDownFn");
        das::addExtern<DAS_BIND_FUN(PointerSecondaryJustPressedFn)>(*this, lib, "pointer_secondary_just_pressed", rd, "PointerSecondaryJustPressedFn");
        das::addExtern<DAS_BIND_FUN(PointerMiddleDownFn)>(*this, lib, "pointer_middle_down", rd, "PointerMiddleDownFn");
        das::addExtern<DAS_BIND_FUN(PointerHoveredFn)>(*this, lib, "pointer_hovered", rd, "PointerHoveredFn");
        das::addExtern<DAS_BIND_FUN(PointerIsTouchFn)>(*this, lib, "pointer_is_touch", rd, "PointerIsTouchFn");
        das::addExtern<DAS_BIND_FUN(PointerActiveFn)>(*this, lib, "pointer_active", rd, "PointerActiveFn");

        das::addExtern<DAS_BIND_FUN(UiActionEventCountFn)>(*this, lib, "ui_action_event_count", rd, "UiActionEventCountFn");
        das::addExtern<DAS_BIND_FUN(UiActionEventIdFn)>(*this, lib, "ui_action_event_id", rd, "UiActionEventIdFn");
        das::addExtern<DAS_BIND_FUN(UiActionEventWindowFn)>(*this, lib, "ui_action_event_window", rd, "UiActionEventWindowFn");
        das::addExtern<DAS_BIND_FUN(UiActionEventNameFn)>(*this, lib, "ui_action_event_name", rd, "UiActionEventNameFn");
        das::addExtern<DAS_BIND_FUN(UiActionEventSourceFn)>(*this, lib, "ui_action_event_source", rd, "UiActionEventSourceFn");
        das::addExtern<DAS_BIND_FUN(UiActionEventArgFn)>(*this, lib, "ui_action_event_arg", rd, "UiActionEventArgFn");

        das::addExtern<DAS_BIND_FUN(NextRandomU32Fn)>(*this, lib, "next_random_u32", mod, "NextRandomU32Fn");
        das::addExtern<DAS_BIND_FUN(NextRandomFloat01Fn)>(*this, lib, "next_random_float01", mod, "NextRandomFloat01Fn");
        das::addExtern<DAS_BIND_FUN(CurrentRngStateFn)>(*this, lib, "current_rng_state", rd, "CurrentRngStateFn");

        // Group 2: Scene & Entities.
        das::addExtern<DAS_BIND_FUN(EntityCountFn)>(*this, lib, "entity_count", rd, "EntityCountFn");
        das::addExtern<DAS_BIND_FUN(EntityCapacityFn)>(*this, lib, "entity_capacity", rd, "EntityCapacityFn");
        das::addExtern<DAS_BIND_FUN(FindEntityIndexByUuidFn)>(*this, lib, "find_entity_index_by_uuid", rd, "FindEntityIndexByUuidFn");
        das::addExtern<DAS_BIND_FUN(EntityUuidHiFn)>(*this, lib, "entity_uuid_hi", rd, "EntityUuidHiFn");
        das::addExtern<DAS_BIND_FUN(EntityUuidLoFn)>(*this, lib, "entity_uuid_lo", rd, "EntityUuidLoFn");
        das::addExtern<DAS_BIND_FUN(EntityParentUuidHiFn)>(*this, lib, "entity_parent_uuid_hi", rd, "EntityParentUuidHiFn");
        das::addExtern<DAS_BIND_FUN(EntityParentUuidLoFn)>(*this, lib, "entity_parent_uuid_lo", rd, "EntityParentUuidLoFn");
        das::addExtern<DAS_BIND_FUN(EntityKindFn)>(*this, lib, "entity_kind", rd, "EntityKindFn");
        das::addExtern<DAS_BIND_FUN(EntityFlagsFn)>(*this, lib, "entity_flags", rd, "EntityFlagsFn");
        das::addExtern<DAS_BIND_FUN(EntityLocalXFn)>(*this, lib, "entity_local_x", rd, "EntityLocalXFn");
        das::addExtern<DAS_BIND_FUN(EntityLocalYFn)>(*this, lib, "entity_local_y", rd, "EntityLocalYFn");
        das::addExtern<DAS_BIND_FUN(EntityLocalRotationFn)>(*this, lib, "entity_local_rotation", rd, "EntityLocalRotationFn");
        das::addExtern<DAS_BIND_FUN(EntityLocalScaleXFn)>(*this, lib, "entity_local_scale_x", rd, "EntityLocalScaleXFn");
        das::addExtern<DAS_BIND_FUN(EntityLocalScaleYFn)>(*this, lib, "entity_local_scale_y", rd, "EntityLocalScaleYFn");
        das::addExtern<DAS_BIND_FUN(EntityWorldXFn)>(*this, lib, "entity_world_x", rd, "EntityWorldXFn");
        das::addExtern<DAS_BIND_FUN(EntityWorldYFn)>(*this, lib, "entity_world_y", rd, "EntityWorldYFn");
        das::addExtern<DAS_BIND_FUN(EntityWorldRotationFn)>(*this, lib, "entity_world_rotation", rd, "EntityWorldRotationFn");
        das::addExtern<DAS_BIND_FUN(EntityVxFn)>(*this, lib, "entity_vx", rd, "EntityVxFn");
        das::addExtern<DAS_BIND_FUN(EntityVyFn)>(*this, lib, "entity_vy", rd, "EntityVyFn");
        das::addExtern<DAS_BIND_FUN(EntityWidthFn)>(*this, lib, "entity_width", rd, "EntityWidthFn");
        das::addExtern<DAS_BIND_FUN(EntityHeightFn)>(*this, lib, "entity_height", rd, "EntityHeightFn");
        das::addExtern<DAS_BIND_FUN(EntityHpFn)>(*this, lib, "entity_hp", rd, "EntityHpFn");
        das::addExtern<DAS_BIND_FUN(EntityCustomFn)>(*this, lib, "entity_custom", rd, "EntityCustomFn");
        das::addExtern<DAS_BIND_FUN(EntityAliveFn)>(*this, lib, "entity_alive", rd, "EntityAliveFn");

        das::addExtern<DAS_BIND_FUN(QueueSpawnEntityFn)>(*this, lib, "queue_spawn_entity", mod, "QueueSpawnEntityFn");
        das::addExtern<DAS_BIND_FUN(QueueDestroyEntityByUuidFn)>(*this, lib, "queue_destroy_entity_by_uuid", mod, "QueueDestroyEntityByUuidFn");
        das::addExtern<DAS_BIND_FUN(QueueSetParentByUuidFn)>(*this, lib, "queue_set_parent_by_uuid", mod, "QueueSetParentByUuidFn");
        das::addExtern<DAS_BIND_FUN(QueueSetLocalTransformByUuidFn)>(*this, lib, "queue_set_local_transform_by_uuid", mod, "QueueSetLocalTransformByUuidFn");
        das::addExtern<DAS_BIND_FUN(QueueSetEntityPropsByUuidFn)>(*this, lib, "queue_set_entity_props_by_uuid", mod, "QueueSetEntityPropsByUuidFn");

        // Group 3: Presentation & Feedback.
        das::addExtern<DAS_BIND_FUN(StageSpriteVisualByUuidFn)>(*this, lib, "stage_sprite_visual_by_uuid", mod, "StageSpriteVisualByUuidFn");
        das::addExtern<DAS_BIND_FUN(StageSpriteUvVisualByUuidFn)>(*this, lib, "stage_sprite_uv_visual_by_uuid", mod, "StageSpriteUvVisualByUuidFn");
        das::addExtern<DAS_BIND_FUN(StageCameraRequestFn)>(*this, lib, "stage_camera_request", mod, "StageCameraRequestFn");
        das::addExtern<DAS_BIND_FUN(StageVfxEventFn)>(*this, lib, "stage_vfx_event", mod, "StageVfxEventFn");

        // Group 4: Persistent Instance Fields & UI / Locale.
        das::addExtern<DAS_BIND_FUN(ScriptTypeGuidFn)>(*this, lib, "script_type_guid", rd, "ScriptTypeGuidFn");
        das::addExtern<DAS_BIND_FUN(ReadFieldI64Fn)>(*this, lib, "read_field_i64", rd, "ReadFieldI64Fn");
        das::addExtern<DAS_BIND_FUN(WriteFieldI64Fn)>(*this, lib, "write_field_i64", mod, "WriteFieldI64Fn");
        das::addExtern<DAS_BIND_FUN(ReadFieldF64Fn)>(*this, lib, "read_field_f64", rd, "ReadFieldF64Fn");
        das::addExtern<DAS_BIND_FUN(WriteFieldF64Fn)>(*this, lib, "write_field_f64", mod, "WriteFieldF64Fn");
        das::addExtern<DAS_BIND_FUN(ReadFieldBoolFn)>(*this, lib, "read_field_bool", rd, "ReadFieldBoolFn");
        das::addExtern<DAS_BIND_FUN(WriteFieldBoolFn)>(*this, lib, "write_field_bool", mod, "WriteFieldBoolFn");
        das::addExtern<DAS_BIND_FUN(StageUiBindI32Fn)>(*this, lib, "stage_ui_bind_i32", mod, "StageUiBindI32Fn");
        das::addExtern<DAS_BIND_FUN(StageUiBindF32Fn)>(*this, lib, "stage_ui_bind_f32", mod, "StageUiBindF32Fn");
        das::addExtern<DAS_BIND_FUN(StageUiBindBoolFn)>(*this, lib, "stage_ui_bind_bool", mod, "StageUiBindBoolFn");
        das::addExtern<DAS_BIND_FUN(StageUiBindTextFn)>(*this, lib, "stage_ui_bind_text", mod, "StageUiBindTextFn");
        das::addExtern<DAS_BIND_FUN(StageUiPushWindowFn)>(*this, lib, "stage_ui_push_window", mod, "StageUiPushWindowFn");
        das::addExtern<DAS_BIND_FUN(StageUiPopWindowFn)>(*this, lib, "stage_ui_pop_window", mod, "StageUiPopWindowFn");
        das::addExtern<DAS_BIND_FUN(StageUiCloseWindowFn)>(*this, lib, "stage_ui_close_window", mod, "StageUiCloseWindowFn");
        das::addExtern<DAS_BIND_FUN(StageUiPopToWindowFn)>(*this, lib, "stage_ui_pop_to_window", mod, "StageUiPopToWindowFn");
        das::addExtern<DAS_BIND_FUN(StageLocaleSwitchFn)>(*this, lib, "stage_locale_switch", mod, "StageLocaleSwitchFn");
        das::addExtern<DAS_BIND_FUN(ActiveLocaleTagFn)>(*this, lib, "active_locale_tag", rd, "ActiveLocaleTagFn");
        das::addExtern<DAS_BIND_FUN(ResolveLocalizedTextFn)>(*this, lib, "resolve_localized_text", rd, "ResolveLocalizedTextFn");

        // Group 5: Level & Lifecycle + Error Latch.
        das::addExtern<DAS_BIND_FUN(RequestLevelSwitchFn)>(*this, lib, "request_level_switch", mod, "RequestLevelSwitchFn");
        das::addExtern<DAS_BIND_FUN(RequestRestartFn)>(*this, lib, "request_restart", mod, "RequestRestartFn");
        das::addExtern<DAS_BIND_FUN(RequestSetPausedFn)>(*this, lib, "request_set_paused", mod, "RequestSetPausedFn");
        das::addExtern<DAS_BIND_FUN(HasPendingLifecycleRequestFn)>(*this, lib, "has_pending_lifecycle_request", rd, "HasPendingLifecycleRequestFn");
        das::addExtern<DAS_BIND_FUN(HasErrorLatchFn)>(*this, lib, "has_error_latch", rd, "HasErrorLatchFn");
    }
};

} // namespace

REGISTER_MODULE(Module_NovaRuntime2D);

namespace nova::runtime2d {
namespace {

void InitRuntime2DDasCore() {
    das::setDasRoot(".");
    NEED_MODULE(Module_BuiltIn);
    NEED_FUSION;
}

void RegisterRuntime2DModule() {
    if (das::Module::require("nova_runtime2d") == nullptr) {
        NEED_MODULE(Module_NovaRuntime2D);
    }
}

void FinalizeRuntime2DInit() {
    das::Module::Initialize();
}

void ShutdownRuntime2DDas() {
    try {
        das::Module::Shutdown();
    } catch (...) {
    }
}

das::CodeOfPolicies MakeRuntimePolicies() {
    das::CodeOfPolicies policy;
    policy.no_unsafe = true;
    policy.no_global_variables = true;
    policy.no_init = true;
    policy.no_init_check = false;
    policy.stack = 64u * 1024u;
    policy.max_heap_allocated = 4u * 1024u * 1024u;
    policy.max_string_heap_allocated = 512u * 1024u;
    policy.fail_on_no_aot = false;
    policy.version_2_syntax = true;
    return policy;
}

// Self-contained isolated program candidate: owns its ModuleGroup, Program,
// Context, cached thunks, source copy, and optional staged schema/fields.
// Never mutates the active candidate until atomic pointer swap.
struct DasProgramCandidate {
    das::ModuleGroup group;
    das::ProgramPtr program;
    das::Context* context = nullptr;
    das::SimFunction* fnStep = nullptr;
    das::SimFunction* fnReset = nullptr;
    bool isWorldContext = false;
    String sourceCopy;
    uint32_t version = 0u;
    bool hasSchema = false;
    ScriptFieldSchemaDesc schema{};
    bool hasStagedFields = false;
    ScriptFields stagedFields{};

    explicit DasProgramCandidate(AllocatorContext alloc) noexcept : sourceCopy(alloc) {}
    ~DasProgramCandidate() {
        delete context;
        context = nullptr;
    }

    DasProgramCandidate(const DasProgramCandidate&) = delete;
    DasProgramCandidate& operator=(const DasProgramCandidate&) = delete;
};

// The three void entry points copy outputs, staged commands and diagnostics into
// host storage. Once the invocation unwinds, no script value is borrowed.
struct InvocationCleanup {
    DasProgramCandidate& candidate;

    ~InvocationCleanup() noexcept {
        das::Context* ctx = candidate.context;
        if (ctx == nullptr || ctx->insideContext != 0u) {
            return;
        }
        try {
            ctx->clearException();
            ctx->restart();
            // In daScript 0.6.6 restart() only resets execution state. A program
            // with persistent globals or initializers may still own heap values.
            if (candidate.program && candidate.program->policies.no_global_variables &&
                candidate.program->policies.no_init) {
                ctx->restartHeaps();
            }
        } catch (...) {
        }
    }
};

[[nodiscard]] Result<void> StageFieldsForSchema(const ScriptFields& currentFields,
                                                const ScriptFieldSchemaDesc& targetSchema,
                                                ScriptFields& outFields,
                                                char* diag, size_t diagCap) noexcept {
    ScriptFields staged{};
    const uint32_t curCount = currentFields.count <= kMaxScriptFields ? currentFields.count : kMaxScriptFields;
    // Preserve values for fields that remain in the target schema.
    for (uint32_t i = 0u; i < curCount; ++i) {
        const ScriptFieldKV& kv = currentFields.entries[i];
        if (IsSchemaTombstone(targetSchema, kv.fieldId)) {
            continue;
        }
        if (FindSchemaField(targetSchema, kv.fieldId) != nullptr) {
            if (staged.count >= kMaxScriptFields) {
                CopyBoundedUtf8(diag, diagCap, "script field capacity exceeded during migration");
                return Result<void>::Failure(
                    MakeScriptError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
            }
            staged.entries[staged.count++] = kv;
        }
    }
    // Initialize newly added fields from declared defaults without truncating.
    for (uint32_t i = 0u; i < targetSchema.fieldCount; ++i) {
        const ScriptFieldDesc& desc = targetSchema.fields[i];
        bool exists = false;
        for (uint32_t j = 0u; j < staged.count; ++j) {
            if (staged.entries[j].fieldId == desc.stableFieldId) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (staged.count >= kMaxScriptFields) {
                CopyBoundedUtf8(diag, diagCap, "script field capacity exceeded during migration");
                return Result<void>::Failure(
                    MakeScriptError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
            }
            staged.entries[staged.count++] = ScriptFieldKV{desc.stableFieldId, desc.defaultValue};
        }
    }
    outFields = staged;
    return Result<void>::Success();
}

} // namespace

struct DasScriptHostImpl {
    AllocatorContext allocator{};
    // Constructed before active/prepared candidates so shutdown always runs after candidate destruction.
    nova::dascript::DasRuntimeLease lease;
    DasProgramCandidate* active = nullptr;
    DasProgramCandidate* prepared = nullptr;
    uint32_t bindingFailures = 0u;
    ScriptFields fields{};
    bool hasSchema = false;
    ScriptFieldSchemaDesc schema{};
    char lastDiag[256]{};

    explicit DasScriptHostImpl(AllocatorContext alloc) noexcept : allocator(alloc) {}
    ~DasScriptHostImpl() {
        delete prepared;
        prepared = nullptr;
        delete active;
        active = nullptr;
    }

    Result<void> AcquireLease() noexcept {
        try {
            lease.Acquire(&InitRuntime2DDasCore, &RegisterRuntime2DModule, &FinalizeRuntime2DInit, &ShutdownRuntime2DDas);
            return Result<void>::Success();
        } catch (...) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "daScript runtime lease initialization failed");
            return Result<void>::Failure(
                MakeScriptError(ErrorCode::InternalError, "daScript runtime lease init failed", 1u));
        }
    }

    Result<void> FieldCapacityFailure() noexcept {
        constexpr const char* message = "script field capacity exceeded";
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), message);
        return Result<void>::Failure(MakeScriptError(ErrorCode::OutOfCapacity, message, 17u));
    }

    Result<void> FieldSchemaFailure(uint64_t fieldId) noexcept {
        char msg[160]{};
        snprintf(msg, sizeof(msg), "script field schema violation field=%llu",
                 static_cast<unsigned long long>(fieldId));
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), msg);
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::IncompatibleContent, "script field schema violation", 18u));
    }

    Result<DasProgramCandidate*> BuildCandidate(StringView moduleName, StringView dasSource, bool isReload,
                                                const ScriptFieldSchemaDesc* candidateSchema) noexcept {
        if (moduleName.IsEmpty() || dasSource.IsEmpty() || moduleName.Size() >= kMaxModuleNameBytes ||
            dasSource.Size() > kMaxScriptSourceBytes ||
            memchr(moduleName.Data(), 0, moduleName.Size()) != nullptr ||
            memchr(dasSource.Data(), 0, dasSource.Size()) != nullptr) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "empty or invalid moduleName or dasSource");
            return Result<DasProgramCandidate*>::Failure(
                MakeScriptError(ErrorCode::InvalidArgument, "invalid script source", 1u));
        }

        const uint32_t activeVersion = active != nullptr ? active->version : 0u;
        if (isReload && activeVersion == UINT32_MAX) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "script version exhausted");
            return Result<DasProgramCandidate*>::Failure(
                MakeScriptError(ErrorCode::Overflow, "script version exhausted", 19u));
        }

        ScriptFields stagedFields{};
        bool hasStagedFields = false;
        if (candidateSchema != nullptr) {
            Result<void> schemaCheck = (isReload && hasSchema)
                                           ? CheckSchemaTransition(schema, *candidateSchema, lastDiag, sizeof(lastDiag))
                                           : ValidateSchemaDesc(*candidateSchema, lastDiag, sizeof(lastDiag));
            if (schemaCheck.IsErr()) {
                ++bindingFailures;
                return Result<DasProgramCandidate*>::Failure(schemaCheck.GetError());
            }
            if (isReload) {
                Result<void> stageRes =
                    StageFieldsForSchema(fields, *candidateSchema, stagedFields, lastDiag, sizeof(lastDiag));
                if (stageRes.IsErr()) {
                    ++bindingFailures;
                    return Result<DasProgramCandidate*>::Failure(stageRes.GetError());
                }
                hasStagedFields = true;
            }
        }

        DasProgramCandidate* candidate = nullptr;
        try {
            candidate = new (std::nothrow) DasProgramCandidate(allocator);
            if (candidate == nullptr) {
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "candidate host OOM");
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::OutOfMemory, "candidate host OOM", 2u));
            }
            if (!candidate->sourceCopy.TryAssignCString(dasSource)) {
                delete candidate;
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::OutOfMemory, "source copy OOM", 2u));
            }
            char vpath[128]{};
            snprintf(vpath, sizeof(vpath), "res://%.*s", static_cast<int>(moduleName.Size()), moduleName.Data());

            auto access = das::make_smart<das::FileAccess>();
            char builtin[512]{};
            snprintf(builtin, sizeof(builtin), "%s/daslib/builtin.das", das::getDasRoot().c_str());
            access->setFileInfo(builtin, das::FileInfoPtr(new das::TextFileInfo(
                reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
            access->setFileInfo(vpath, das::FileInfoPtr(new das::TextFileInfo(
                candidate->sourceCopy.TryCStr(), static_cast<uint32_t>(dasSource.Size()), false)));
            access->lock();

            das::TextWriter log;
            candidate->program = das::compileDaScript(vpath, access, log, candidate->group, MakeRuntimePolicies());
            if (!candidate->program || candidate->program->failed()) {
                delete candidate;
                ++bindingFailures;
                const auto logStr = log.str();
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                logStr.empty() ? "daScript compile failed" : logStr.c_str());
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::InvalidArgument, "daScript compile failed", 3u));
            }

            // Per-file options override CodeOfPolicies in daScript 0.6.6; reject unapproved overrides.
            for (const auto& option : candidate->program->options) {
                if (StringView(option.name.c_str()) != StringView("gen2")) {
                    char msg[160]{};
                    snprintf(msg, sizeof(msg), "unapproved script option: %.96s", option.name.c_str());
                    delete candidate;
                    ++bindingFailures;
                    CopyBoundedUtf8(lastDiag, sizeof(lastDiag), msg);
                    return Result<DasProgramCandidate*>::Failure(
                        MakeScriptError(ErrorCode::CompileFailed, "unapproved script option", 8u));
                }
            }

            candidate->context = new (std::nothrow) das::Context(candidate->program->getContextStackSize());
            if (candidate->context == nullptr) {
                delete candidate;
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::OutOfMemory, "daScript context OOM", 4u));
            }
            if (!candidate->program->simulate(*candidate->context, log)) {
                delete candidate;
                ++bindingFailures;
                const auto logStr = log.str();
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                logStr.empty() ? "daScript simulate failed" : logStr.c_str());
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::InvalidState, "daScript simulate failed", 5u));
            }

            bool stepUnique = false;
            das::SimFunction* stepFn = candidate->context->findFunction("on_step", stepUnique);
            bool isWorldMode = false;
            bool stepValid = false;
            if (stepFn != nullptr && stepUnique && stepFn->debugInfo != nullptr) {
                if (das::verifyCall<void, ScriptWorldBridgeCtx&>(stepFn->debugInfo, candidate->group)) {
                    isWorldMode = true;
                    stepValid = true;
                } else if (das::verifyCall<void, ScriptStepCtx&>(stepFn->debugInfo, candidate->group)) {
                    isWorldMode = false;
                    stepValid = true;
                }
            }
            if (!stepValid) {
                delete candidate;
                ++bindingFailures;
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                "missing or incompatible export on_step(var world: Runtime2DWorldCtx | Runtime2DStepCtx)");
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::IncompatibleContent, "invalid on_step signature", 6u));
            }
            if (isReload && active != nullptr && isWorldMode != active->isWorldContext) {
                delete candidate;
                ++bindingFailures;
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                "hot-reload cannot switch between Runtime2DStepCtx and Runtime2DWorldCtx");
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::IncompatibleContent, "hot-reload script mode mismatch", 6u));
            }

            bool resetUnique = false;
            das::SimFunction* resetFn = candidate->context->findFunction("on_reset", resetUnique);
            das::SimFunction* resetAny = candidate->context->findFunction("on_reset");
            if (resetAny != nullptr) {
                const bool resetValid =
                    resetFn != nullptr && resetUnique && resetFn->debugInfo != nullptr &&
                    (isWorldMode ? das::verifyCall<void, ScriptWorldBridgeCtx&>(resetFn->debugInfo, candidate->group)
                                 : das::verifyCall<void, ScriptStepCtx&>(resetFn->debugInfo, candidate->group));
                if (!resetValid) {
                    delete candidate;
                    ++bindingFailures;
                    CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                    isWorldMode ? "incompatible export on_reset(var world: Runtime2DWorldCtx)"
                                                : "incompatible export on_reset(var ctx: Runtime2DStepCtx)");
                    return Result<DasProgramCandidate*>::Failure(
                        MakeScriptError(ErrorCode::IncompatibleContent, "invalid on_reset signature", 9u));
                }
            }

            candidate->fnStep = stepFn;
            candidate->fnReset = resetFn;
            candidate->isWorldContext = isWorldMode;
            candidate->version = isReload ? (activeVersion + 1u) : 1u;
            if (candidateSchema != nullptr) {
                candidate->hasSchema = true;
                candidate->schema = *candidateSchema;
                candidate->hasStagedFields = hasStagedFields;
                candidate->stagedFields = stagedFields;
            }
            return Result<DasProgramCandidate*>::Success(candidate);
        } catch (...) {
            delete candidate;
            ++bindingFailures;
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "daScript exception caught at bridge boundary");
            return Result<DasProgramCandidate*>::Failure(
                MakeScriptError(ErrorCode::InternalError, "daScript bridge exception", 7u));
        }
    }

    Result<void> CommitPrepared() noexcept {
        if (prepared == nullptr) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "no prepared reload candidate");
            return Result<void>::Failure(MakeScriptError(ErrorCode::NotFound, "no prepared reload candidate", 34u));
        }
        // No-allocation, no-fail atomic swap of active candidate and staged state.
        DasProgramCandidate* oldActive = active;
        active = prepared;
        prepared = nullptr;
        if (active->hasSchema) {
            schema = active->schema;
            hasSchema = true;
        }
        if (active->hasStagedFields) {
            fields = active->stagedFields;
        }
        delete oldActive;
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
        return Result<void>::Success();
    }

    Result<void> InvokeWorldEntry(das::SimFunction* fn, IScriptWorldContext& world, const char* opLabel) noexcept {
        if (active == nullptr || active->context == nullptr || !active->isWorldContext) {
            return Result<void>::Failure(
                MakeScriptError(ErrorCode::InvalidState, "no active Runtime2DWorldCtx program", 40u));
        }
        if (fn == nullptr) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
            return Result<void>::Success();
        }
        ScriptWorldBridgeCtx bridgeCtx{};
        bridgeCtx.world = &world;
        bridgeCtx.stepInfo = world.StepInfo();
        InvocationCleanup cleanup{*active};

        try {
            active->context->clearException();
            vec4f arg = das::cast<ScriptWorldBridgeCtx*>::from(&bridgeCtx);
            active->context->evalWithCatch(fn, &arg);
            if (const char* exc = active->context->getException()) {
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                exc[0] != '\0' ? exc : opLabel);
                const Error err = MakeScriptError(ErrorCode::InvalidState, opLabel, 41u);
                world.LatchScriptFault(err);
                return Result<void>::Failure(err);
            }
        } catch (...) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "C++ exception during daScript world invocation");
            const Error err = MakeScriptError(ErrorCode::InternalError, "daScript world exception", 42u);
            world.LatchScriptFault(err);
            return Result<void>::Failure(err);
        }

        const ScriptErrorLatch latch = world.ErrorLatch();
        if (latch.hasError) {
            CopyBoundedView(lastDiag, sizeof(lastDiag), latch.firstError.message);
            return Result<void>::Failure(latch.firstError);
        }
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
        return Result<void>::Success();
    }
};

DasScriptHost2D::~DasScriptHost2D() {
    Shutdown();
}

Result<void> DasScriptHost2D::Initialize(AllocatorContext allocator) noexcept {
    Shutdown();
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    void* mem = allocator.allocate(allocator.state, sizeof(DasScriptHostImpl), alignof(DasScriptHostImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::OutOfMemory, "DasScriptHostImpl alloc failed", 2u));
    }
    m_allocator = allocator;
    m_impl = new (mem) DasScriptHostImpl(allocator);
    Result<void> leaseRes = m_impl->AcquireLease();
    if (leaseRes.IsErr()) {
        Shutdown();
        return leaseRes;
    }
    return Result<void>::Success();
}

void DasScriptHost2D::Shutdown() noexcept {
    if (m_impl != nullptr) {
        m_impl->~DasScriptHostImpl();
        m_allocator.deallocate(m_allocator.state, m_impl, sizeof(DasScriptHostImpl), alignof(DasScriptHostImpl));
        m_impl = nullptr;
    }
    m_allocator = AllocatorContext{};
}

bool DasScriptHost2D::IsInitialized() const noexcept {
    return m_impl != nullptr;
}

bool DasScriptHost2D::SupportsWorldContext() const noexcept {
    return IsWorldContextProgram();
}

bool DasScriptHost2D::IsWorldContextProgram() const noexcept {
    return m_impl != nullptr && m_impl->active != nullptr && m_impl->active->isWorldContext;
}

Result<void> DasScriptHost2D::ResetWorld(IScriptWorldContext& world) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 40u));
    }
    if (m_impl->active == nullptr || !m_impl->active->isWorldContext) {
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::UnsupportedPlatform, "active script does not implement Runtime2DWorldCtx", 40u));
    }
    return m_impl->InvokeWorldEntry(m_impl->active->fnReset, world, "daScript world reset exception");
}

Result<void> DasScriptHost2D::StepWorld(IScriptWorldContext& world) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 40u));
    }
    if (m_impl->active == nullptr || !m_impl->active->isWorldContext) {
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::UnsupportedPlatform, "active script does not implement Runtime2DWorldCtx", 40u));
    }
    return m_impl->InvokeWorldEntry(m_impl->active->fnStep, world, "daScript world step exception");
}

Result<void> DasScriptHost2D::BindFieldSchema(const ScriptFieldSchemaDesc& candidateSchema) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    if (m_impl->prepared != nullptr) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "cannot rebind schema while reload is prepared");
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::InvalidState, "prepared reload pending", 35u));
    }
    Result<void> check = m_impl->hasSchema
                             ? CheckSchemaTransition(m_impl->schema, candidateSchema, m_impl->lastDiag,
                                                     sizeof(m_impl->lastDiag))
                             : ValidateSchemaDesc(candidateSchema, m_impl->lastDiag, sizeof(m_impl->lastDiag));
    if (check.IsErr()) {
        ++m_impl->bindingFailures;
        return check;
    }
    // Validate currently held fields against the target schema before committing.
    const uint32_t curCount = m_impl->fields.count <= kMaxScriptFields ? m_impl->fields.count : kMaxScriptFields;
    for (uint32_t i = 0u; i < curCount; ++i) {
        const uint64_t fid = m_impl->fields.entries[i].fieldId;
        if (IsSchemaTombstone(candidateSchema, fid) || FindSchemaField(candidateSchema, fid) == nullptr) {
            ++m_impl->bindingFailures;
            return m_impl->FieldSchemaFailure(fid);
        }
    }
    m_impl->schema = candidateSchema;
    m_impl->hasSchema = true;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::ValidateSchemaCompatibility(const ScriptFieldSchemaDesc& candidateSchema) const noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    char scratchDiag[256]{};
    return m_impl->hasSchema ? CheckSchemaTransition(m_impl->schema, candidateSchema, scratchDiag, sizeof(scratchDiag))
                             : ValidateSchemaDesc(candidateSchema, scratchDiag, sizeof(scratchDiag));
}

bool DasScriptHost2D::HasBoundFieldSchema() const noexcept {
    return m_impl != nullptr && m_impl->hasSchema;
}

uint64_t DasScriptHost2D::BoundTypeGuid() const noexcept {
    return (m_impl != nullptr && m_impl->hasSchema) ? m_impl->schema.typeGuid : 0u;
}

Result<void> DasScriptHost2D::LoadSource(StringView moduleName, StringView dasSource) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    auto built = m_impl->BuildCandidate(moduleName, dasSource, false, nullptr);
    if (built.IsErr()) {
        return built.GetError();
    }
    // Atomic replacement only after isolated candidate succeeded.
    delete m_impl->prepared;
    m_impl->prepared = nullptr;
    DasProgramCandidate* oldActive = m_impl->active;
    m_impl->active = built.Value();
    m_impl->fields = ScriptFields{};
    delete oldActive;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::PrepareReload(StringView moduleName, StringView dasSource) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    if (m_impl->prepared != nullptr) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "prepared reload candidate already pending");
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::InvalidState, "prepared reload already pending", 36u));
    }
    auto built = m_impl->BuildCandidate(moduleName, dasSource, true, nullptr);
    if (built.IsErr()) {
        return built.GetError();
    }
    m_impl->prepared = built.Value();
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::PrepareReloadWithSchema(StringView moduleName, StringView dasSource,
                                                      const ScriptFieldSchemaDesc& candidateSchema) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    if (m_impl->prepared != nullptr) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "prepared reload candidate already pending");
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::InvalidState, "prepared reload already pending", 36u));
    }
    auto built = m_impl->BuildCandidate(moduleName, dasSource, true, &candidateSchema);
    if (built.IsErr()) {
        return built.GetError();
    }
    m_impl->prepared = built.Value();
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::CommitPreparedReload() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    return m_impl->CommitPrepared();
}

void DasScriptHost2D::CancelPreparedReload() noexcept {
    if (m_impl != nullptr && m_impl->prepared != nullptr) {
        delete m_impl->prepared;
        m_impl->prepared = nullptr;
    }
}

bool DasScriptHost2D::HasPreparedReload() const noexcept {
    return m_impl != nullptr && m_impl->prepared != nullptr;
}

uint32_t DasScriptHost2D::PreparedVersion() const noexcept {
    return (m_impl != nullptr && m_impl->prepared != nullptr) ? m_impl->prepared->version : 0u;
}

Result<void> DasScriptHost2D::TryReload(StringView moduleName, StringView dasSource) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    Result<void> prep = PrepareReload(moduleName, dasSource);
    if (prep.IsErr()) {
        return prep;
    }
    return CommitPreparedReload();
}

Result<void> DasScriptHost2D::Step(const ScriptTickInput& input, ScriptTickOutput& out) noexcept {
    out = ScriptTickOutput{};
    if (m_impl == nullptr || m_impl->active == nullptr || m_impl->active->context == nullptr ||
        m_impl->active->fnStep == nullptr || m_impl->active->isWorldContext) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "no active legacy daScript program", 10u));
    }

    // Commit fields and output together only after script execution, schema, and capacity checks pass.
    ScriptFields candidateFields = m_impl->fields;
    candidateFields.overflow = false;
    candidateFields.schemaViolation = false;
    candidateFields.invalidFieldId = 0u;
    ScriptTickOutput candidateOut{};
    candidateOut.scriptVersion = m_impl->active->version;

    ScriptStepCtx ctx{};
    ctx.simTick = input.simTick;
    ctx.moveX = input.moveX;
    ctx.moveY = input.moveY;
    ctx.jumpPressed = input.jumpPressed;
    ctx.primaryPressed = input.primaryPressed;
    ctx.secondaryPressed = input.secondaryPressed;
    ctx.uiActionClicked = input.uiActionClicked;
    ctx.levelId = input.levelId;
    ctx.fields = &candidateFields;
    ctx.schema = m_impl->hasSchema ? &m_impl->schema : nullptr;
    ctx.out = &candidateOut;
    InvocationCleanup cleanup{*m_impl->active};

    try {
        m_impl->active->context->clearException();
        vec4f arg = das::cast<ScriptStepCtx*>::from(&ctx);
        m_impl->active->context->evalWithCatch(m_impl->active->fnStep, &arg);
        if (const char* exc = m_impl->active->context->getException()) {
            CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag),
                            exc[0] != '\0' ? exc : "daScript runtime exception");
            out = ScriptTickOutput{};
            return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "daScript runtime exception", 11u));
        }

        if (candidateFields.overflow) {
            out = ScriptTickOutput{};
            return m_impl->FieldCapacityFailure();
        }
        if (candidateFields.schemaViolation) {
            out = ScriptTickOutput{};
            return m_impl->FieldSchemaFailure(candidateFields.invalidFieldId);
        }
        m_impl->fields = candidateFields;
        out = candidateOut;
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
        return Result<void>::Success();
    } catch (...) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "C++ exception during daScript Step");
        out = ScriptTickOutput{};
        return Result<void>::Failure(MakeScriptError(ErrorCode::InternalError, "daScript step exception", 12u));
    }
}

Result<void> DasScriptHost2D::ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept {
    outCount = 0u;
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 13u));
    }
    if (m_impl->fields.overflow || m_impl->fields.count > kMaxScriptFields) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::OutOfCapacity, "script state overflow", 17u));
    }
    if (outFields.Size() < m_impl->fields.count) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::OutOfCapacity, "script state buffer too small", 13u));
    }
    if (m_impl->fields.count > 0u && outFields.Data() == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidArgument, "null export state buffer", 13u));
    }
    for (uint32_t i = 0u; i < m_impl->fields.count; ++i) {
        outFields[i] = m_impl->fields.entries[i];
    }
    outCount = m_impl->fields.count;
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::ImportState(Span<const ScriptFieldKV> fields) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 14u));
    }
    if (fields.Size() > kMaxScriptFields) {
        return m_impl->FieldCapacityFailure();
    }
    if (fields.Size() > 0u && fields.Data() == nullptr) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "null import state buffer");
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidArgument, "null import state buffer", 14u));
    }
    const uint32_t n = static_cast<uint32_t>(fields.Size());
    ScriptFields candidate{};
    for (uint32_t i = 0u; i < n; ++i) {
        const ScriptFieldKV& kv = fields[i];
        for (uint32_t j = 0u; j < i; ++j) {
            if (candidate.entries[j].fieldId == kv.fieldId) {
                CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "duplicate script fieldId in ImportState");
                return Result<void>::Failure(
                    MakeScriptError(ErrorCode::AlreadyExists, "duplicate script fieldId", 14u));
            }
        }
        if (m_impl->hasSchema) {
            if (IsSchemaTombstone(m_impl->schema, kv.fieldId) ||
                FindSchemaField(m_impl->schema, kv.fieldId) == nullptr) {
                return m_impl->FieldSchemaFailure(kv.fieldId);
            }
        }
        candidate.entries[i] = kv;
    }
    candidate.count = n;
    m_impl->fields = candidate;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::Reset() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 15u));
    }
    if (m_impl->active != nullptr && m_impl->active->isWorldContext) {
        m_impl->fields = ScriptFields{};
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
        return Result<void>::Success();
    }
    ScriptFields candidateFields{};
    if (m_impl->active != nullptr && m_impl->active->context != nullptr && m_impl->active->fnReset != nullptr) {
        ScriptTickOutput dummyOut{};
        ScriptStepCtx ctx{};
        ctx.fields = &candidateFields;
        ctx.schema = m_impl->hasSchema ? &m_impl->schema : nullptr;
        ctx.out = &dummyOut;
        InvocationCleanup cleanup{*m_impl->active};
        try {
            m_impl->active->context->clearException();
            vec4f arg = das::cast<ScriptStepCtx*>::from(&ctx);
            m_impl->active->context->evalWithCatch(m_impl->active->fnReset, &arg);
            if (const char* exc = m_impl->active->context->getException()) {
                CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag),
                                exc[0] != '\0' ? exc : "daScript reset exception");
                return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "daScript reset exception", 15u));
            }
        } catch (...) {
            CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "C++ exception during daScript Reset");
            return Result<void>::Failure(MakeScriptError(ErrorCode::InternalError, "daScript reset C++ exception", 16u));
        }
    }
    if (candidateFields.overflow) {
        return m_impl->FieldCapacityFailure();
    }
    if (candidateFields.schemaViolation) {
        return m_impl->FieldSchemaFailure(candidateFields.invalidFieldId);
    }
    m_impl->fields = candidateFields;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

uint32_t DasScriptHost2D::CurrentVersion() const noexcept {
    return (m_impl != nullptr && m_impl->active != nullptr) ? m_impl->active->version : 0u;
}

uint32_t DasScriptHost2D::BindingFailureCount() const noexcept {
    return m_impl != nullptr ? m_impl->bindingFailures : 0u;
}

StringView DasScriptHost2D::LastDiagnostic() const noexcept {
    return m_impl != nullptr ? StringView(m_impl->lastDiag) : StringView();
}

} // namespace nova::runtime2d
