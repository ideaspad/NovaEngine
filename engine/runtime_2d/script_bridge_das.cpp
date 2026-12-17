// Isolated private daScript 0.6.6 bridge TU per ADR-0012.
// No daScript or STL type escapes this translation unit; public interface is pure Foundation.

#include "script_host_2d.hpp"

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

} // namespace nova::runtime2d::detail

MAKE_TYPE_FACTORY(Runtime2DStepCtx, nova::runtime2d::detail::ScriptStepCtx);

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

class Module_NovaRuntime2D final : public das::Module {
public:
    Module_NovaRuntime2D() : das::Module("nova_runtime2d") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        addAnnotation(new das::ManagedStructureAnnotation<ScriptStepCtx, false>("Runtime2DStepCtx", lib));
        const auto mod = das::SideEffects::modifyExternal;
        const auto rd = das::SideEffects::accessExternal;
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
    }
};

} // namespace

REGISTER_MODULE(Module_NovaRuntime2D);

namespace nova::runtime2d {
namespace {

thread_local uint32_t g_dasUsers = 0u;

class DasRuntimeLease {
public:
    DasRuntimeLease() {
        if (g_dasUsers == 0u) {
            das::setDasRoot(".");
            NEED_MODULE(Module_BuiltIn);
            NEED_FUSION;
            NEED_MODULE(Module_NovaRuntime2D);
            das::Module::Initialize();
        }
        ++g_dasUsers;
    }

    ~DasRuntimeLease() {
        if (--g_dasUsers == 0u) {
            try {
                das::Module::Shutdown();
            } catch (...) {
            }
        }
    }

    DasRuntimeLease(const DasRuntimeLease&) = delete;
    DasRuntimeLease& operator=(const DasRuntimeLease&) = delete;
};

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

void ResetContextAfterFault(das::Context* ctx) noexcept {
    if (ctx == nullptr) {
        return;
    }
    try {
        ctx->clearException();
        ctx->restart();
    } catch (...) {
    }
}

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
    DasRuntimeLease lease;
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
            if (stepFn == nullptr || !stepUnique || stepFn->debugInfo == nullptr ||
                !das::verifyCall<void, ScriptStepCtx&>(stepFn->debugInfo, candidate->group)) {
                delete candidate;
                ++bindingFailures;
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                "missing or incompatible export on_step(var ctx: Runtime2DStepCtx)");
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::IncompatibleContent, "invalid on_step signature", 6u));
            }

            bool resetUnique = false;
            das::SimFunction* resetFn = candidate->context->findFunction("on_reset", resetUnique);
            das::SimFunction* resetAny = candidate->context->findFunction("on_reset");
            if (resetAny != nullptr) {
                if (resetFn == nullptr || !resetUnique || resetFn->debugInfo == nullptr ||
                    !das::verifyCall<void, ScriptStepCtx&>(resetFn->debugInfo, candidate->group)) {
                    delete candidate;
                    ++bindingFailures;
                    CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                    "incompatible export on_reset(var ctx: Runtime2DStepCtx)");
                    return Result<DasProgramCandidate*>::Failure(
                        MakeScriptError(ErrorCode::IncompatibleContent, "invalid on_reset signature", 9u));
                }
            }

            candidate->fnStep = stepFn;
            candidate->fnReset = resetFn;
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
        m_impl->active->fnStep == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "no active daScript program", 10u));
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

    try {
        m_impl->active->context->clearException();
        vec4f arg = das::cast<ScriptStepCtx*>::from(&ctx);
        m_impl->active->context->evalWithCatch(m_impl->active->fnStep, &arg);
        if (const char* exc = m_impl->active->context->getException()) {
            CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag),
                            exc[0] != '\0' ? exc : "daScript runtime exception");
            ResetContextAfterFault(m_impl->active->context);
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
        ResetContextAfterFault(m_impl->active->context);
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
    ScriptFields candidateFields{};
    if (m_impl->active != nullptr && m_impl->active->context != nullptr && m_impl->active->fnReset != nullptr) {
        ScriptTickOutput dummyOut{};
        ScriptStepCtx ctx{};
        ctx.fields = &candidateFields;
        ctx.schema = m_impl->hasSchema ? &m_impl->schema : nullptr;
        ctx.out = &dummyOut;
        try {
            m_impl->active->context->clearException();
            vec4f arg = das::cast<ScriptStepCtx*>::from(&ctx);
            m_impl->active->context->evalWithCatch(m_impl->active->fnReset, &arg);
            if (const char* exc = m_impl->active->context->getException()) {
                CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag),
                                exc[0] != '\0' ? exc : "daScript reset exception");
                ResetContextAfterFault(m_impl->active->context);
                return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "daScript reset exception", 15u));
            }
        } catch (...) {
            ResetContextAfterFault(m_impl->active->context);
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
