// Isolated private daScript 0.6.6 bridge TU per ADR-0012.
// No daScript or STL type escapes this translation unit; public interface is pure Foundation.
// Implements both the unified G13/G14 IScriptWorldContext bridge (5 core primitive groups)
// and legacy Runtime2DStepCtx compatibility during transition.

#include "script_host_2d.hpp"
#include "script_world_api.hpp"
#include "../modules/dascript/dascript_diagnostics.hpp"
#include "../modules/dascript/dascript_runtime_lease.hpp"

#include <atomic>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if NOVA_DASCRIPT_DEV_INSPECT
#include <time.h>
#endif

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
// Kept compact (< 768 B) so WASM 64 KiB stack budget is never threatened; string returns
// allocate directly into daScript's per-call stringHeap (reclaimed by InvocationCleanup).
struct ScriptWorldBridgeCtx {
    IScriptWorldContext* world = nullptr;
    ScriptStepInfo stepInfo{};
    uint64_t programGeneration = 1u;
    ScriptBatchBudgetTracker batch{};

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

    ScriptNearestEntityQueryState nearestEntity{};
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

[[nodiscard]] Result<void> ValidateSchemaDesc(const ScriptFieldSchemaDesc& schema, char* diag, size_t diagCap,
                                              uint64_t* outFieldId = nullptr) noexcept {
    if (outFieldId != nullptr) {
        *outFieldId = 0u;
    }
    auto fail = [&](ErrorCode code, const char* msg, uint32_t pos, uint64_t fid = 0u) noexcept {
        if (outFieldId != nullptr) {
            *outFieldId = fid;
        }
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
                return fail(ErrorCode::AlreadyExists, "duplicate tombstoneFieldId in script field schema", 23u, tomb);
            }
        }
    }
    for (uint32_t i = 0u; i < schema.fieldCount; ++i) {
        const ScriptFieldDesc& f = schema.fields[i];
        if (f.stableFieldId == 0u) {
            return fail(ErrorCode::InvalidArgument, "script field schema has zero stableFieldId", 24u);
        }
        if ((f.flags & ScriptFieldTransient) != 0u && (f.flags & ScriptFieldSave) != 0u) {
            return fail(ErrorCode::InvalidArgument, "script field combines Transient and Save", 25u, f.stableFieldId);
        }
        if (IsSchemaTombstone(schema, f.stableFieldId)) {
            return fail(ErrorCode::IncompatibleContent, "script field schema reuses tombstoneFieldId", 26u,
                        f.stableFieldId);
        }
        for (uint32_t j = 0u; j < i; ++j) {
            if (schema.fields[j].stableFieldId == f.stableFieldId) {
                return fail(ErrorCode::AlreadyExists, "duplicate stableFieldId in script field schema", 27u,
                            f.stableFieldId);
            }
        }
    }
    return Result<void>::Success();
}

constexpr uint32_t kMaxScriptFieldAliases = 8u;
constexpr size_t kMaxScriptIdentBytes = 48u;

struct ScriptFieldAliasEntry {
    uint64_t stableFieldId = 0u;
    char name[kMaxScriptIdentBytes]{};
    uint32_t aliasCount = 0u;
    char aliases[kMaxScriptFieldAliases][kMaxScriptIdentBytes]{};
};

struct ScriptFieldAliasTable {
    ScriptFieldAliasEntry entries[kMaxScriptFields]{};
    uint32_t count = 0u;
    bool strictAliasRequired = false;
};

[[nodiscard]] bool IsValidScriptIdent(StringView s) noexcept {
    if (s.IsEmpty() || s.Size() >= kMaxScriptIdentBytes) {
        return false;
    }
    for (size_t i = 0u; i < s.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s.Data()[i]);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ParseUint64Decimal(StringView s, uint64_t& out) noexcept {
    out = 0u;
    if (s.IsEmpty()) {
        return false;
    }
    for (size_t i = 0u; i < s.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s.Data()[i]);
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (out > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        out = out * 10u + digit;
    }
    return true;
}

[[nodiscard]] const ScriptFieldAliasEntry* FindAliasEntry(const ScriptFieldAliasTable& table,
                                                          uint64_t stableFieldId) noexcept {
    const uint32_t n = table.count <= kMaxScriptFields ? table.count : kMaxScriptFields;
    for (uint32_t i = 0u; i < n; ++i) {
        if (table.entries[i].stableFieldId == stableFieldId) {
            return &table.entries[i];
        }
    }
    return nullptr;
}

[[nodiscard]] bool AliasEntryHasAlias(const ScriptFieldAliasEntry& entry, StringView alias) noexcept {
    const uint32_t n = entry.aliasCount <= kMaxScriptFieldAliases ? entry.aliasCount : kMaxScriptFieldAliases;
    for (uint32_t i = 0u; i < n; ++i) {
        if (StringView(entry.aliases[i]) == alias) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool AliasEntriesShareAliasTarget(const ScriptFieldAliasEntry& oldEntry,
                                                const ScriptFieldAliasEntry& newEntry) noexcept {
    if (oldEntry.name[0] != '\0' && AliasEntryHasAlias(newEntry, StringView(oldEntry.name))) {
        return true;
    }
    const uint32_t oldAliasCount =
        oldEntry.aliasCount <= kMaxScriptFieldAliases ? oldEntry.aliasCount : kMaxScriptFieldAliases;
    for (uint32_t i = 0u; i < oldAliasCount; ++i) {
        if (oldEntry.aliases[i][0] != '\0' && AliasEntryHasAlias(newEntry, StringView(oldEntry.aliases[i]))) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] Result<void> ValidateScriptAliasTable(const ScriptFieldAliasTable& table,
                                                    const ScriptFieldSchemaDesc* schema,
                                                    char* diag, size_t diagCap,
                                                    uint64_t* outFieldId = nullptr) noexcept {
    if (outFieldId != nullptr) {
        *outFieldId = 0u;
    }
    auto fail = [&](ErrorCode code, const char* msg, uint32_t pos, uint64_t fid = 0u) noexcept {
        if (outFieldId != nullptr) {
            *outFieldId = fid;
        }
        CopyBoundedUtf8(diag, diagCap, msg);
        return Result<void>::Failure(MakeScriptError(code, msg, pos));
    };
    if (table.count > kMaxScriptFields) {
        return fail(ErrorCode::OutOfCapacity, "script field alias table exceeds 16-field limit", 60u);
    }
    for (uint32_t i = 0u; i < table.count; ++i) {
        const ScriptFieldAliasEntry& e = table.entries[i];
        if (e.stableFieldId == 0u) {
            return fail(ErrorCode::InvalidArgument, "script field alias directive has zero id", 61u);
        }
        if (!IsValidScriptIdent(StringView(e.name))) {
            return fail(ErrorCode::InvalidArgument, "script field alias directive has invalid name", 62u,
                        e.stableFieldId);
        }
        if (schema != nullptr) {
            if (IsSchemaTombstone(*schema, e.stableFieldId)) {
                return fail(ErrorCode::IncompatibleContent,
                            "script field alias directive references tombstoned field", 63u, e.stableFieldId);
            }
            if (FindSchemaField(*schema, e.stableFieldId) == nullptr) {
                return fail(ErrorCode::NotFound, "script field alias directive references undeclared field", 64u,
                            e.stableFieldId);
            }
        }
        if (e.aliasCount > kMaxScriptFieldAliases) {
            return fail(ErrorCode::OutOfCapacity, "script field alias count exceeds maximum", 65u, e.stableFieldId);
        }
        for (uint32_t a = 0u; a < e.aliasCount; ++a) {
            const StringView aliasView(e.aliases[a]);
            if (!IsValidScriptIdent(aliasView)) {
                return fail(ErrorCode::InvalidArgument, "script field alias is empty or invalid", 66u,
                            e.stableFieldId);
            }
            if (aliasView == StringView(e.name)) {
                return fail(ErrorCode::InvalidArgument, "script field alias matches its own canonical name", 67u,
                            e.stableFieldId);
            }
            for (uint32_t pa = 0u; pa < a; ++pa) {
                if (StringView(e.aliases[pa]) == aliasView) {
                    return fail(ErrorCode::AlreadyExists, "duplicate alias on same script field", 68u,
                                e.stableFieldId);
                }
            }
        }
        for (uint32_t j = 0u; j < i; ++j) {
            const ScriptFieldAliasEntry& prev = table.entries[j];
            if (prev.stableFieldId == e.stableFieldId) {
                return fail(ErrorCode::AlreadyExists, "duplicate @nova.field id directive", 69u, e.stableFieldId);
            }
            if (StringView(prev.name) == StringView(e.name)) {
                return fail(ErrorCode::AlreadyExists, "duplicate canonical field name in script", 70u,
                            e.stableFieldId);
            }
            for (uint32_t a = 0u; a < e.aliasCount; ++a) {
                const StringView aliasView(e.aliases[a]);
                if (StringView(prev.name) == aliasView) {
                    return fail(ErrorCode::AlreadyExists,
                                "script field alias collides with another field canonical name", 71u,
                                e.stableFieldId);
                }
                if (AliasEntryHasAlias(prev, aliasView)) {
                    return fail(ErrorCode::AlreadyExists,
                                "script field alias collides with another field alias", 72u, e.stableFieldId);
                }
            }
            if (AliasEntryHasAlias(prev, StringView(e.name))) {
                return fail(ErrorCode::AlreadyExists,
                            "script field canonical name collides with another field alias", 73u, e.stableFieldId);
            }
        }
    }
    return Result<void>::Success();
}

// Parses optional pure-comment C19 schema metadata directives from daScript source:
//   // @nova.policy strict_alias
//   // @nova.field id=<u64> name=<ident> [aliases=<a1,a2,...>]
[[nodiscard]] Result<void> ParseScriptFieldAliasDirectives(StringView dasSource,
                                                           ScriptFieldAliasTable& out,
                                                           char* diag, size_t diagCap,
                                                           uint64_t* outFieldId = nullptr) noexcept {
    out = ScriptFieldAliasTable{};
    if (outFieldId != nullptr) {
        *outFieldId = 0u;
    }
    auto fail = [&](ErrorCode code, const char* msg, uint32_t pos, uint64_t fid = 0u) noexcept {
        if (outFieldId != nullptr) {
            *outFieldId = fid;
        }
        CopyBoundedUtf8(diag, diagCap, msg);
        return Result<void>::Failure(MakeScriptError(code, msg, pos));
    };

    const char* data = dasSource.Data();
    const size_t size = dasSource.Size();
    size_t pos = 0u;
    while (pos < size) {
        size_t lineEnd = pos;
        while (lineEnd < size && data[lineEnd] != '\n' && data[lineEnd] != '\r') {
            ++lineEnd;
        }
        size_t cur = pos;
        while (cur < lineEnd && (data[cur] == ' ' || data[cur] == '\t')) {
            ++cur;
        }
        if (cur + 2u <= lineEnd && data[cur] == '/' && data[cur + 1u] == '/') {
            cur += 2u;
            while (cur < lineEnd && (data[cur] == ' ' || data[cur] == '\t')) {
                ++cur;
            }
            const StringView rest(data + cur, lineEnd - cur);
            if (rest.StartsWith(StringView("@nova.policy"))) {
                size_t p = 12u;
                while (p < rest.Size() && (rest.Data()[p] == ' ' || rest.Data()[p] == '\t')) {
                    ++p;
                }
                size_t tokEnd = p;
                while (tokEnd < rest.Size() && rest.Data()[tokEnd] != ' ' && rest.Data()[tokEnd] != '\t') {
                    ++tokEnd;
                }
                const StringView policyTok(rest.Data() + p, tokEnd - p);
                if (policyTok == StringView("strict_alias")) {
                    out.strictAliasRequired = true;
                } else if (policyTok == StringView("strict_backward")) {
                    out.strictAliasRequired = false;
                } else {
                    return fail(ErrorCode::InvalidArgument, "unknown @nova.policy directive", 74u);
                }
            } else if (rest.StartsWith(StringView("@nova.field"))) {
                if (out.count >= kMaxScriptFields) {
                    return fail(ErrorCode::OutOfCapacity, "@nova.field directives exceed 16-field limit", 75u);
                }
                ScriptFieldAliasEntry entry{};
                bool hasId = false;
                bool hasName = false;
                size_t p = 11u;
                while (p < rest.Size()) {
                    while (p < rest.Size() && (rest.Data()[p] == ' ' || rest.Data()[p] == '\t')) {
                        ++p;
                    }
                    if (p >= rest.Size()) {
                        break;
                    }
                    size_t tokEnd = p;
                    while (tokEnd < rest.Size() && rest.Data()[tokEnd] != ' ' && rest.Data()[tokEnd] != '\t') {
                        ++tokEnd;
                    }
                    const StringView tok(rest.Data() + p, tokEnd - p);
                    p = tokEnd;
                    if (tok.StartsWith(StringView("id="))) {
                        const StringView val(tok.Data() + 3u, tok.Size() - 3u);
                        uint64_t parsedId = 0u;
                        if (!ParseUint64Decimal(val, parsedId) || parsedId == 0u) {
                            return fail(ErrorCode::InvalidArgument, "invalid @nova.field id=", 76u);
                        }
                        entry.stableFieldId = parsedId;
                        hasId = true;
                    } else if (tok.StartsWith(StringView("name="))) {
                        const StringView val(tok.Data() + 5u, tok.Size() - 5u);
                        if (!IsValidScriptIdent(val)) {
                            return fail(ErrorCode::InvalidArgument, "invalid @nova.field name=", 77u,
                                        entry.stableFieldId);
                        }
                        CopyBoundedView(entry.name, sizeof(entry.name), val);
                        hasName = true;
                    } else if (tok.StartsWith(StringView("aliases="))) {
                        const StringView list(tok.Data() + 8u, tok.Size() - 8u);
                        if (list.IsEmpty()) {
                            return fail(ErrorCode::InvalidArgument, "empty @nova.field aliases=", 78u,
                                        entry.stableFieldId);
                        }
                        size_t aPos = 0u;
                        while (aPos <= list.Size()) {
                            size_t comma = aPos;
                            while (comma < list.Size() && list.Data()[comma] != ',') {
                                ++comma;
                            }
                            const StringView item(list.Data() + aPos, comma - aPos);
                            if (!IsValidScriptIdent(item)) {
                                return fail(ErrorCode::InvalidArgument, "invalid alias in @nova.field aliases=", 79u,
                                            entry.stableFieldId);
                            }
                            if (entry.aliasCount >= kMaxScriptFieldAliases) {
                                return fail(ErrorCode::OutOfCapacity, "too many aliases in @nova.field directive",
                                            80u, entry.stableFieldId);
                            }
                            CopyBoundedView(entry.aliases[entry.aliasCount++], kMaxScriptIdentBytes, item);
                            if (comma >= list.Size()) {
                                break;
                            }
                            aPos = comma + 1u;
                        }
                    } else {
                        return fail(ErrorCode::InvalidArgument, "unrecognized token in @nova.field directive", 81u,
                                    entry.stableFieldId);
                    }
                }
                if (!hasId || !hasName) {
                    return fail(ErrorCode::InvalidArgument, "@nova.field requires id= and name=", 82u,
                                entry.stableFieldId);
                }
                out.entries[out.count++] = entry;
            }
        }
        pos = lineEnd;
        while (pos < size && (data[pos] == '\r' || data[pos] == '\n')) {
            ++pos;
        }
    }
    return ValidateScriptAliasTable(out, nullptr, diag, diagCap, outFieldId);
}

[[nodiscard]] Result<void> CheckAliasTransition(const ScriptFieldAliasTable& currentAliases,
                                                const ScriptFieldAliasTable& candidateAliases,
                                                char* diag, size_t diagCap,
                                                uint64_t* outFieldId = nullptr) noexcept {
    if (outFieldId != nullptr) {
        *outFieldId = 0u;
    }
    const bool strictAlias = currentAliases.strictAliasRequired || candidateAliases.strictAliasRequired;
    if (!strictAlias) {
        return Result<void>::Success();
    }
    const uint32_t curCount = currentAliases.count <= kMaxScriptFields ? currentAliases.count : kMaxScriptFields;
    for (uint32_t i = 0u; i < curCount; ++i) {
        const ScriptFieldAliasEntry& oldEntry = currentAliases.entries[i];
        const ScriptFieldAliasEntry* nextEntry = FindAliasEntry(candidateAliases, oldEntry.stableFieldId);
        if (nextEntry == nullptr) {
            continue;
        }
        if (StringView(oldEntry.name) != StringView(nextEntry->name)) {
            if (!AliasEntryHasAlias(*nextEntry, StringView(oldEntry.name))) {
                if (outFieldId != nullptr) {
                    *outFieldId = oldEntry.stableFieldId;
                }
                constexpr const char* msg = "property renamed without preserving previous name as alias";
                CopyBoundedUtf8(diag, diagCap, msg);
                return Result<void>::Failure(MakeScriptError(ErrorCode::IncompatibleContent, msg, 83u));
            }
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> CheckSchemaTransition(const ScriptFieldSchemaDesc& current,
                                                 const ScriptFieldSchemaDesc& candidate,
                                                 char* diag, size_t diagCap,
                                                 uint64_t* outFieldId = nullptr) noexcept {
    if (outFieldId != nullptr) {
        *outFieldId = 0u;
    }
    auto fail = [&](ErrorCode code, const char* msg, uint32_t pos, uint64_t fid = 0u) noexcept {
        if (outFieldId != nullptr) {
            *outFieldId = fid;
        }
        CopyBoundedUtf8(diag, diagCap, msg);
        return Result<void>::Failure(MakeScriptError(code, msg, pos));
    };
    Result<void> valid = ValidateSchemaDesc(candidate, diag, diagCap, outFieldId);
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
                        "candidate schema reuses tombstoneFieldId", 29u, tomb);
        }
        if (!IsSchemaTombstone(candidate, tomb)) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema dropped tombstoneFieldId", 30u, tomb);
        }
    }
    for (uint32_t i = 0u; i < current.fieldCount; ++i) {
        const ScriptFieldDesc& oldField = current.fields[i];
        const ScriptFieldDesc* nextField = FindSchemaField(candidate, oldField.stableFieldId);
        if (nextField == nullptr) {
            if ((oldField.flags & (ScriptFieldSave | ScriptFieldObserve)) != 0u &&
                !IsSchemaTombstone(candidate, oldField.stableFieldId)) {
                return fail(ErrorCode::IncompatibleContent,
                            "candidate schema removed published field without tombstoneFieldId",
                            37u, oldField.stableFieldId);
            }
            continue;
        }
        if (oldField.exactTypeGuid != nextField->exactTypeGuid) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema changed exactTypeGuid for stableFieldId", 31u, oldField.stableFieldId);
        }
        if ((oldField.flags & ScriptFieldReadable) != 0u && (nextField->flags & ScriptFieldReadable) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Readable contract flag", 38u, oldField.stableFieldId);
        }
        if ((oldField.flags & ScriptFieldWritable) != 0u && (nextField->flags & ScriptFieldWritable) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Writable contract flag", 39u, oldField.stableFieldId);
        }
        if ((oldField.flags & ScriptFieldExport) != 0u && (nextField->flags & ScriptFieldExport) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Export contract flag", 40u, oldField.stableFieldId);
        }
        if ((oldField.flags & ScriptFieldSave) != 0u && (nextField->flags & ScriptFieldSave) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Save contract flag", 32u, oldField.stableFieldId);
        }
        if ((oldField.flags & ScriptFieldObserve) != 0u && (nextField->flags & ScriptFieldObserve) == 0u) {
            return fail(ErrorCode::IncompatibleContent,
                        "candidate schema lost Observe contract flag", 33u, oldField.stableFieldId);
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
        const ScriptFieldDesc* desc = FindSchemaField(*ctx.schema, id);
        if (IsSchemaTombstone(*ctx.schema, id) || desc == nullptr || (desc->flags & ScriptFieldReadable) == 0u) {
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
double WorldFixedDtFn(const ScriptWorldBridgeCtx& ctx) { return ctx.stepInfo.fixedDt; }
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
uint32_t InputDeclaredActionCountFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const uint32_t n = ctx.world->DeclaredActionCount();
    return n < 64u ? n : 64u;
}
bool ResolveActionAt(ScriptWorldBridgeCtx& ctx, uint32_t index, ScriptActionState& out) noexcept {
    out = ScriptActionState{};
    if (ctx.world == nullptr) {
        return false;
    }
    if (index >= 64u) {
        const Error err{ErrorCode::InvalidArgument, StringView("Runtime2D.Script"),
                        StringView("action index out of range"), 3u};
        ctx.world->LatchScriptFault(err);
        return false;
    }
    const Result<ScriptActionState> res = ctx.world->ReadActionAt(index);
    if (res.IsErr()) {
        return false;
    }
    out = res.Value();
    return true;
}
uint64_t InputReadActionAtIdFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) ? st.actionId : 0u;
}
float InputReadActionAtXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) ? st.x : 0.0f;
}
float InputReadActionAtYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) ? st.y : 0.0f;
}
bool InputReadActionAtHeldFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) && st.held;
}
bool InputReadActionAtJustPressedFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) && st.justPressed;
}
bool InputReadActionAtJustReleasedFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) && st.justReleased;
}
bool InputReadActionAtBufferedFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptActionState st{};
    return ResolveActionAt(ctx, index, st) && st.buffered;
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
uint64_t UiActionEventSequenceFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptUiActionEvent* ev = ResolveCachedUiEvent(ctx, index);
    return ev != nullptr ? ev->sequence : 0u;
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
float EntityWorldScaleXFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->world.scaleX : 1.0f;
}
float EntityWorldScaleYFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->world.scaleY : 1.0f;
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
// Shared pre-append latch helper ensuring identical first-error indices across Interpreter & NanoAOT.
void LatchBridgeFirstError(ScriptWorldBridgeCtx& ctx,
                           nova::presentation::contract::ContractError code,
                           nova::presentation::contract::ErrorStage stage,
                           uint32_t opIndex,
                           uint64_t fieldId = 0u,
                           uint32_t requiredCap = 0u,
                           uint32_t availCap = 0u) noexcept {
    using namespace nova::presentation::contract;
    const FirstError fe = FirstError::Make(code, stage, opIndex, UINT32_MAX, 0u, 0u, fieldId, requiredCap, availCap);
    ctx.batch.LatchExternalError(fe);
    if (ctx.world != nullptr) {
        ctx.world->LatchFirstError(fe);
    }
}

int64_t EntityCustomFn(ScriptWorldBridgeCtx& ctx, uint32_t index, uint32_t slot) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    if (e == nullptr) {
        return 0;
    }
    if (slot >= 4u) {
        const uint32_t nextOp = ctx.batch.totalOps + 1u;
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 2u);
        return 0;
    }
    return e->custom[slot];
}
bool EntityAliveFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr && e->alive;
}
bool EntityActiveFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr && e->active;
}
uint32_t EntityLayerMaskFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    const ScriptEntitySnapshot* e = ResolveCachedEntity(ctx, index);
    return e != nullptr ? e->layerMask : 0u;
}

[[nodiscard]] bool BeginBridgeCoreOp(ScriptWorldBridgeCtx& ctx,
                                     ScriptUnifiedOpCode op,
                                     uint32_t payloadBytes,
                                     uint32_t& outOpIndex) noexcept {
    using namespace nova::presentation::contract;
    if (ctx.world == nullptr) {
        return false;
    }
    if (ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    outOpIndex = ctx.batch.totalOps + 1u;
    if (!ctx.batch.TryAcceptOp(op, payloadBytes, ErrorStage::BatchEncode)) {
        ctx.world->LatchFirstError(ctx.batch.errorLatch.First());
        return false;
    }
    return true;
}

[[nodiscard]] bool FinishBridgeCoreOp(ScriptWorldBridgeCtx& ctx, uint32_t opIndex, const Result<void>& res) noexcept {
    if (res.IsOk()) {
        return true;
    }
    LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                          nova::presentation::contract::ErrorStage::FixedStepPreflight, opIndex);
    return false;
}

bool QueueSpawnEntityFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t parentHi,
                        uint64_t parentLo, uint32_t kind, uint32_t flags, float x, float y, float rotRad,
                        float scaleX, float scaleY, float width, float height, int32_t hp) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if ((uuidHi == 0u && uuidLo == 0u) || !ValidateScale2D(scaleX, scaleY) || !isfinite(x) || !isfinite(y) ||
        !isfinite(rotRad) || !ValidateNonNegativeFinite(width) || !ValidateNonNegativeFinite(height)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 1u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::SpawnEntity, 72u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->QueueSpawnEntity(desc));
}
bool QueueDestroyEntityByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (uuidHi == 0u && uuidLo == 0u) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 2u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::DestroyEntity, 16u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->QueueDestroyEntityByUuid(ScriptEntityUuid{uuidHi, uuidLo}));
}
bool QueueSetParentByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t childHi, uint64_t childLo,
                            uint64_t parentHi, uint64_t parentLo) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if ((childHi == 0u && childLo == 0u) || (childHi == parentHi && childLo == parentLo)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 3u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::SetParent, 32u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx,
                              ctx.world->QueueSetParentByUuid(ScriptEntityUuid{childHi, childLo},
                                                              ScriptEntityUuid{parentHi, parentLo}));
}
bool QueueSetLocalTransformByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                    float x, float y, float rotRad, float scaleX, float scaleY) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if ((uuidHi == 0u && uuidLo == 0u) || !isfinite(x) || !isfinite(y) || !isfinite(rotRad) ||
        !ValidateScale2D(scaleX, scaleY)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 4u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::SetLocalTransform, 36u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx,
                              ctx.world->QueueSetLocalTransformByUuid(ScriptEntityUuid{uuidHi, uuidLo},
                                                                      ScriptTransform2D{x, y, rotRad, scaleX, scaleY}));
}
bool QueueSetEntityPropsByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                 uint32_t kind, uint32_t flags, float vx, float vy, float width, float height,
                                 int32_t hp, int64_t c0, int64_t c1, int64_t c2, int64_t c3) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if ((uuidHi == 0u && uuidLo == 0u) || !isfinite(vx) || !isfinite(vy) || !ValidateNonNegativeFinite(width) ||
        !ValidateNonNegativeFinite(height)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 5u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::SetEntityProps, 80u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->QueueSetEntityPropsByUuid(ScriptEntityUuid{uuidHi, uuidLo}, patch));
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
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    ScriptSpriteVisualDesc desc{};
    if ((uuidHi == 0u && uuidLo == 0u) || !DecodeShapeKind(shapeRaw, desc.shape) ||
        !DecodeBlendMode(blendRaw, desc.blend) || !DecodeSamplerMode(samplerRaw, desc.sampler) ||
        !ValidateNonNegativeFinite(cornerRadius) || !isfinite(zOrder)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 6u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageSpriteVisual, 80u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageSpriteVisualByUuid(ScriptEntityUuid{uuidHi, uuidLo}, desc));
}

bool StageSpriteUvVisualByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                 uint64_t textureAssetId, float u0, float v0, float u1, float v1,
                                 uint32_t colorRgba, int32_t shapeRaw, int32_t blendRaw, int32_t samplerRaw,
                                 float cornerRadius, uint32_t materialSlotId, float zOrder,
                                 int32_t sortLayer, bool visible) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    ScriptSpriteVisualDesc desc{};
    if ((uuidHi == 0u && uuidLo == 0u) || !DecodeShapeKind(shapeRaw, desc.shape) ||
        !DecodeBlendMode(blendRaw, desc.blend) || !DecodeSamplerMode(samplerRaw, desc.sampler) ||
        !isfinite(u0) || !isfinite(v0) || !isfinite(u1) || !isfinite(v1) ||
        !ValidateNonNegativeFinite(cornerRadius) || !isfinite(zOrder)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 6u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageSpriteVisual, 96u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageSpriteVisualByUuid(ScriptEntityUuid{uuidHi, uuidLo}, desc));
}

bool StageCameraRequestFn(ScriptWorldBridgeCtx& ctx, float x, float y, float zoom, float rotRad,
                          bool setPos, bool setZoom, bool setRot, bool snapImmediate) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if ((setPos && (!isfinite(x) || !isfinite(y))) || (setZoom && !ValidatePositiveFinite(zoom)) ||
        (setRot && !isfinite(rotRad))) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 7u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageCameraRequest(req));
}

bool StageVfxEventFn(ScriptWorldBridgeCtx& ctx, uint64_t effectAssetId, uint64_t attachHi, uint64_t attachLo,
                     float x, float y, float dirX, float dirY, uint32_t burstCount,
                     uint32_t tintRgba, float scale) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(x) || !isfinite(y) || !isfinite(dirX) || !isfinite(dirY) || !ValidatePositiveFinite(scale)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 8u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageVfxEvent, 56u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageVfxEvent(ev));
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
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::WriteField, 32u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->WriteFieldI64(typeGuid, stableFieldId, value));
}
double ReadFieldF64Fn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, double fallbackValue) {
    if (ctx.world == nullptr) {
        return fallbackValue;
    }
    Result<double> res = ctx.world->ReadFieldF64(typeGuid, stableFieldId, fallbackValue);
    return res.IsOk() ? res.Value() : fallbackValue;
}
bool WriteFieldF64Fn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, double value) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(value)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 9u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::WriteField, 32u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->WriteFieldF64(typeGuid, stableFieldId, value));
}
bool ReadFieldBoolFn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, bool fallbackValue) {
    if (ctx.world == nullptr) {
        return fallbackValue;
    }
    Result<bool> res = ctx.world->ReadFieldBool(typeGuid, stableFieldId, fallbackValue);
    return res.IsOk() ? res.Value() : fallbackValue;
}
bool WriteFieldBoolFn(ScriptWorldBridgeCtx& ctx, uint64_t typeGuid, uint64_t stableFieldId, bool value) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::WriteField, 32u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->WriteFieldBool(typeGuid, stableFieldId, value));
}

bool StageUiBindI32Fn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, int32_t value) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiBind, 48u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageUiBindInt32(SafeView(modelName), SafeView(fieldName), value));
}
bool StageUiBindF32Fn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, float value) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(value)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 10u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiBind, 48u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx,
                              ctx.world->StageUiBindFloat32(SafeView(modelName), SafeView(fieldName), value));
}
bool StageUiBindBoolFn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, bool value) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiBind, 48u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageUiBindBool(SafeView(modelName), SafeView(fieldName), value));
}
bool StageUiBindTextFn(ScriptWorldBridgeCtx& ctx, const char* modelName, const char* fieldName, const char* utf8Text) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiBind, 64u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(
        ctx, opIdx, ctx.world->StageUiBindText(SafeView(modelName), SafeView(fieldName), SafeView(utf8Text)));
}

bool StageUiPushWindowFn(ScriptWorldBridgeCtx& ctx, int32_t layerModeRaw, const char* windowId,
                         const char* rmlAsset, const char* styleAsset, const char* defaultFocusId,
                         const char* backdropId, bool handleBack, bool closeOnBackdrop) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    ScriptUiWindowCommand cmd{};
    if (!DecodeUiLayerMode(layerModeRaw, cmd.layerMode)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 11u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiWindow, 96u, opIdx)) {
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
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageUiWindowCommand(cmd));
}
bool StageUiPopWindowFn(ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiWindow, 32u, opIdx)) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    cmd.kind = ScriptUiWindowCommandKind::Pop;
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageUiWindowCommand(cmd));
}
bool StageUiCloseWindowFn(ScriptWorldBridgeCtx& ctx, const char* windowId) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiWindow, 48u, opIdx)) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    cmd.kind = ScriptUiWindowCommandKind::Close;
    cmd.windowId = SafeView(windowId);
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageUiWindowCommand(cmd));
}
bool StageUiPopToWindowFn(ScriptWorldBridgeCtx& ctx, const char* windowId) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageUiWindow, 48u, opIdx)) {
        return false;
    }
    ScriptUiWindowCommand cmd{};
    cmd.kind = ScriptUiWindowCommandKind::PopTo;
    cmd.windowId = SafeView(windowId);
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageUiWindowCommand(cmd));
}

bool StageLocaleSwitchFn(ScriptWorldBridgeCtx& ctx, const char* localeTag) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageLocaleSwitch, 32u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageLocaleSwitch(SafeView(localeTag)));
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
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::RequestLevelSwitch, 48u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->RequestLevelSwitch(targetLevelId, SafeView(targetSceneName)));
}
bool RequestRestartFn(ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::RequestRestart, 8u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->RequestRestart());
}
bool RequestSetPausedFn(ScriptWorldBridgeCtx& ctx, bool paused) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::RequestSetPaused, 8u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->RequestSetPaused(paused));
}
bool HasPendingLifecycleRequestFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->HasPendingLifecycleRequest();
}
bool HasErrorLatchFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.batch.errorLatch.HasError() || (ctx.world != nullptr && ctx.world->ErrorLatch().hasError);
}

// --- Group 6 (P21): Unified Presentation Operation Table, Receipts & Generation ---
uint64_t WorldProgramGenerationFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.programGeneration;
}
char* PresentationProtocolDigestFn(const ScriptWorldBridgeCtx& ctx, das::Context* dasCtx, das::LineInfoArg* at) {
    const StringView dig =
        ctx.world != nullptr ? ctx.world->PresentationProtocolDigest() : StringView(kScriptPresentationProtocolDigestSha256);
    return AllocDasString(dasCtx, at, dig);
}
uint32_t FirstErrorOpIndexFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.batch.errorLatch.HasError()) {
        return ctx.batch.errorLatch.First().opIndex;
    }
    return ctx.world != nullptr ? ctx.world->FirstErrorRecord().opIndex : 0u;
}
uint32_t FirstErrorCodeFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.batch.errorLatch.HasError()) {
        return static_cast<uint32_t>(ctx.batch.errorLatch.First().code);
    }
    return ctx.world != nullptr ? static_cast<uint32_t>(ctx.world->FirstErrorRecord().code) : 0u;
}
uint32_t PresActiveReceiptCountFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const uint32_t n = ctx.world->ActivePresentationReceiptCount();
    return n < 64u ? n : 64u;
}
uint32_t PresValidateTicketGenerationFn(const ScriptWorldBridgeCtx& ctx, uint64_t ticketWorldKey,
                                        uint64_t ticketRequestId, uint32_t ticketProgramVersion) {
    if (ctx.world == nullptr) {
        return static_cast<uint32_t>(nova::presentation::contract::ContractError::InvalidState);
    }
    nova::presentation::contract::AsyncTicket ticket{};
    ticket.requestId = ticketRequestId;
    ticket.session = 1u;
    ticket.world.raw = ticketWorldKey;
    ticket.programVersion = ticketProgramVersion;
    const Result<void> res = ctx.world->ValidateTicketGeneration(ticket);
    return static_cast<uint32_t>(ErrorCodeToContractError(res.Code()));
}
uint64_t PresReceiptIdAtFn(const ScriptWorldBridgeCtx& ctx, uint32_t index) {
    // Keep the same bounded active window as Nano's receiptIds[64] snapshot.
    if (ctx.world == nullptr || index >= 64u) {
        return 0u;
    }
    IScriptWorldContext::PresentationReceiptSummary summary{};
    return ctx.world->ReadActivePresentationReceiptAt(index, summary) ? summary.requestId : 0u;
}
bool PresReceiptExistsFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    return ctx.world != nullptr && requestId != 0u && ctx.world->QueryPresentationReceipt(requestId).IsOk();
}
int32_t PresReceiptStatusFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    if (ctx.world == nullptr || requestId == 0u) {
        return 0;
    }
    const auto res = ctx.world->QueryPresentationReceipt(requestId);
    if (res.IsErr()) {
        return 0;
    }
    return static_cast<int32_t>(res.Value().status);
}
uint32_t PresReceiptErrorFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    if (ctx.world == nullptr || requestId == 0u) {
        return 0u;
    }
    const auto res = ctx.world->QueryPresentationReceipt(requestId);
    if (res.IsErr()) {
        return 0u;
    }
    return static_cast<uint32_t>(res.Value().errorCode);
}
uint64_t PresReceiptHandleFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    if (ctx.world == nullptr || requestId == 0u) {
        return 0u;
    }
    const auto res = ctx.world->QueryPresentationReceipt(requestId);
    if (res.IsErr()) {
        return 0u;
    }
    const auto& rcpt = res.Value();
    return rcpt.resultHandle.IsValid() ? static_cast<uint64_t>(rcpt.resultHandle.slot) : uint64_t{0u};
}
uint32_t PresReceiptHandleKindFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    if (ctx.world == nullptr || requestId == 0u) {
        return 0u;
    }
    const auto res = ctx.world->QueryPresentationReceipt(requestId);
    if (res.IsErr()) {
        return 0u;
    }
    const auto& rcpt = res.Value();
    return rcpt.resultHandle.IsValid() ? static_cast<uint32_t>(rcpt.resultHandle.kind) : 0u;
}
uint32_t PresReceiptHandleGenerationFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    if (ctx.world == nullptr || requestId == 0u) {
        return 0u;
    }
    const auto res = ctx.world->QueryPresentationReceipt(requestId);
    if (res.IsErr()) {
        return 0u;
    }
    const auto& rcpt = res.Value();
    return rcpt.resultHandle.IsValid() ? rcpt.resultHandle.generation : 0u;
}
uint32_t PresReceiptPlayGenFn(const ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    if (ctx.world == nullptr || requestId == 0u) {
        return 0u;
    }
    const auto res = ctx.world->QueryPresentationReceipt(requestId);
    if (res.IsErr()) {
        return 0u;
    }
    const auto& rcpt = res.Value();
    return rcpt.resultHandle.IsValid() ? rcpt.resultHandle.playGeneration : 0u;
}
bool PresReceiptAckFn(ScriptWorldBridgeCtx& ctx, uint64_t requestId) {
    return ctx.world != nullptr && requestId != 0u && ctx.world->AcknowledgePresentationReceipt(requestId).IsOk();
}

[[nodiscard]] uint32_t SubmitPresCmd(ScriptWorldBridgeCtx& ctx, const ScriptPresentationCmd& cmd, bool& outOk) noexcept {
    using namespace nova::presentation::contract;
    outOk = false;
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    const FirstError valErr = ValidatePresentationCommand(cmd, nextOp, ctx.batch.createdLocalRefs);
    if (valErr.HasError()) {
        ctx.batch.LatchExternalError(valErr);
        ctx.world->LatchFirstError(valErr);
        return 0u;
    }
    uint32_t localRef = 0u;
    if (!ctx.batch.TryAcceptOp(cmd.opcode, static_cast<uint32_t>(kScriptPresentationCmdWireBytes),
                               ErrorStage::BatchEncode, &localRef)) {
        ctx.world->LatchFirstError(ctx.batch.errorLatch.First());
        return 0u;
    }
    const Result<uint32_t> hostRes = ctx.world->StagePresentationCommand(cmd);
    if (hostRes.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(hostRes.Code()), ErrorStage::FixedStepPreflight, nextOp,
                              static_cast<uint64_t>(cmd.opcode));
        return 0u;
    }
    outOk = true;
    return UnifiedOpCreatesLocalRef(cmd.opcode) ? (hostRes.Value() != 0u ? hostRes.Value() : localRef) : 0u;
}

bool SubmitPresBool(ScriptWorldBridgeCtx& ctx, const ScriptPresentationCmd& cmd) noexcept {
    bool ok = false;
    (void)SubmitPresCmd(ctx, cmd, ok);
    return ok;
}

// Family 1: Create & Assemble (16..25)
bool PresPrefabPrewarmFn(ScriptWorldBridgeCtx& ctx, uint64_t assetGuid, uint64_t scopeId) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresPrefabPrewarm;
    c.assetGuid = assetGuid;
    c.keyA = scopeId;
    return SubmitPresBool(ctx, c);
}
uint32_t PresPrefabInstantiateFn(ScriptWorldBridgeCtx& ctx, uint64_t assetGuid, uint64_t uuidHi, uint64_t uuidLo,
                                 uint32_t parentLocalRef, uint64_t scopeId, float x, float y, float scaleX, float scaleY) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
    c.assetGuid = assetGuid;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.secondaryLocalRef = parentLocalRef;
    c.keyA = scopeId;
    c.f0 = x;
    c.f1 = y;
    c.f2 = scaleX;
    c.f3 = scaleY;
    bool ok = false;
    return SubmitPresCmd(ctx, c, ok);
}
bool PresPrefabPatchFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey,
                       uint64_t fieldId, uint64_t valueBits) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresPrefabPatch;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.keyB = fieldId;
    c.valueBits = valueBits;
    return SubmitPresBool(ctx, c);
}
bool PresComponentAddFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compTypeGuid, uint64_t compLocalKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresComponentAdd;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.keyB = compTypeGuid;
    return SubmitPresBool(ctx, c);
}
bool PresComponentEnableFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey, bool enabled) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresComponentEnable;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.flags = enabled ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool PresComponentSetParentFn(ScriptWorldBridgeCtx& ctx, uint32_t childLocalRef, uint32_t parentLocalRef, bool keepWorld) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresComponentSetParent;
    c.targetLocalRef = childLocalRef;
    c.secondaryLocalRef = parentLocalRef;
    c.flags = keepWorld ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool PresComponentRemoveFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresComponentRemove;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    return SubmitPresBool(ctx, c);
}
bool PresSpriteBindFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey,
                      uint64_t spriteGuid, bool flipX, bool flipY) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpriteBind;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.assetGuid = spriteGuid;
    c.flags = static_cast<uint16_t>((flipX ? 1u : 0u) | (flipY ? 2u : 0u));
    return SubmitPresBool(ctx, c);
}
bool PresOrderSetGroupFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t groupId,
                         uint32_t axisMode, int32_t order) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresOrderSetGroup;
    c.targetLocalRef = targetLocalRef;
    c.u32A = groupId;
    c.u32B = axisMode;
    c.i32A = order;
    return SubmitPresBool(ctx, c);
}
bool PresOrderInsertAtSlotFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t hostLocalRef, uint64_t slotKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresOrderInsertAtSlot;
    c.targetLocalRef = targetLocalRef;
    c.secondaryLocalRef = hostLocalRef;
    c.keyA = slotKey;
    return SubmitPresBool(ctx, c);
}

// Family 2: Character & Skill (26..35)
uint32_t PresEffectPlayFn(ScriptWorldBridgeCtx& ctx, uint64_t effectAssetGuid, uint32_t attachLocalRef,
                          uint64_t socketKey, uint32_t timeDomain, float x, float y, float scale, uint32_t burstCount) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresEffectPlay;
    c.assetGuid = effectAssetGuid;
    c.targetLocalRef = attachLocalRef;
    c.keyA = socketKey;
    c.u32A = timeDomain;
    c.u32B = burstCount;
    c.f0 = x;
    c.f1 = y;
    c.f2 = scale;
    bool ok = false;
    return SubmitPresCmd(ctx, c, ok);
}
bool PresEffectBurstFn(ScriptWorldBridgeCtx& ctx, uint32_t instLocalRef, uint32_t playGen,
                       uint32_t burstCount, float scale) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresEffectBurst;
    c.targetLocalRef = instLocalRef;
    c.u32A = playGen;
    c.u32B = burstCount;
    c.f2 = scale;
    return SubmitPresBool(ctx, c);
}
bool PresSpinePlayTrackFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t trackIndex,
                          uint64_t animKey, bool loop, float mixDurationSec) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    c.targetLocalRef = targetLocalRef;
    c.u32A = trackIndex;
    c.keyB = animKey;
    c.flags = loop ? 1u : 0u;
    c.f2 = mixDurationSec;
    return SubmitPresBool(ctx, c);
}
bool PresSpinePlayTrackByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint32_t trackIndex,
                                uint64_t animKey, bool loop, float mixDurationSec) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.u32A = trackIndex;
    c.keyB = animKey;
    c.flags = loop ? 1u : 0u;
    c.f2 = mixDurationSec;
    return SubmitPresBool(ctx, c);
}
bool PresSpinePlayTrackWithMixTableFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t trackIndex,
                                      uint64_t animKey, bool loop) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    c.targetLocalRef = targetLocalRef;
    c.u32A = trackIndex;
    c.keyB = animKey;
    c.flags = static_cast<uint16_t>((loop ? 1u : 0u) | 2u);
    c.f2 = 0.0f;
    return SubmitPresBool(ctx, c);
}
bool PresSpinePlayTrackWithMixTableByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo,
                                            uint32_t trackIndex, uint64_t animKey, bool loop) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpinePlayTrack;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.u32A = trackIndex;
    c.keyB = animKey;
    c.flags = static_cast<uint16_t>((loop ? 1u : 0u) | 2u);
    c.f2 = 0.0f;
    return SubmitPresBool(ctx, c);
}
bool PresSpineSetSkinFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t skinKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    c.targetLocalRef = targetLocalRef;
    c.keyB = skinKey;
    return SubmitPresBool(ctx, c);
}
bool PresSpineSetSkinByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t skinKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.keyB = skinKey;
    return SubmitPresBool(ctx, c);
}
bool SubmitSpineCompositeSkin(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t uuidHi, uint64_t uuidLo,
                              uint64_t skinKey0, uint64_t skinKey1, uint64_t skinKey2, uint64_t skinKey3) noexcept {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (skinKey0 == 0u || skinKey0 > UINT32_MAX || skinKey1 == 0u || skinKey1 > UINT32_MAX ||
        skinKey2 > UINT32_MAX || skinKey3 > UINT32_MAX || (skinKey2 == 0u && skinKey3 != 0u)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 2u);
        return false;
    }
    const uint16_t layerCount = (skinKey3 != 0u) ? 4u : ((skinKey2 != 0u) ? 3u : 2u);
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
    c.targetLocalRef = targetLocalRef;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.flags = layerCount;
    c.keyB = (skinKey0 & UINT64_C(0xFFFFFFFF)) | ((skinKey1 & UINT64_C(0xFFFFFFFF)) << 32u);
    c.keyA = (skinKey2 & UINT64_C(0xFFFFFFFF)) | ((skinKey3 & UINT64_C(0xFFFFFFFF)) << 32u);
    return SubmitPresBool(ctx, c);
}
bool PresSpineSetCompositeSkinFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t skinKey0,
                                 uint64_t skinKey1, uint64_t skinKey2, uint64_t skinKey3) {
    return SubmitSpineCompositeSkin(ctx, targetLocalRef, 0u, 0u, skinKey0, skinKey1, skinKey2, skinKey3);
}
bool PresSpineSetCompositeSkinByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t skinKey0,
                                       uint64_t skinKey1, uint64_t skinKey2, uint64_t skinKey3) {
    return SubmitSpineCompositeSkin(ctx, 0u, uuidHi, uuidLo, skinKey0, skinKey1, skinKey2, skinKey3);
}
uint32_t PresSpineBindSocketFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t socketKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
    c.targetLocalRef = targetLocalRef;
    c.keyA = socketKey;
    bool ok = false;
    return SubmitPresCmd(ctx, c, ok);
}
uint32_t PresSpineBindSocketByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t socketKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineBindSocket;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.keyA = socketKey;
    bool ok = false;
    return SubmitPresCmd(ctx, c, ok);
}
bool PresSpineSplitSlotFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t slotKey, int32_t splitOrder) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineSplitSlot;
    c.targetLocalRef = targetLocalRef;
    c.keyA = slotKey;
    c.i32A = splitOrder;
    return SubmitPresBool(ctx, c);
}
bool PresSpineSplitSlotByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t slotKey,
                                int32_t splitOrder) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresSpineSplitSlot;
    c.uuidHigh = uuidHi;
    c.uuidLow = uuidLo;
    c.keyA = slotKey;
    c.i32A = splitOrder;
    return SubmitPresBool(ctx, c);
}
bool SubmitSpineMixRule(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t uuidHi, uint64_t uuidLo,
                        uint64_t fromAnimKey, uint64_t toAnimKey, float durationSec) noexcept {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (fromAnimKey > UINT32_MAX || toAnimKey > UINT32_MAX) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 2u);
        return false;
    }
    ScriptSpineMixRuleCmd rule{};
    rule.actorUuid = ScriptEntityUuid{uuidHi, uuidLo};
    rule.targetLocalRef = targetLocalRef;
    rule.fromAnimKey = static_cast<uint32_t>(fromAnimKey);
    rule.toAnimKey = static_cast<uint32_t>(toAnimKey);
    rule.durationSec = durationSec;
    const auto valErr = ValidateSpineMixRuleCmd(rule, nextOp, ctx.batch.createdLocalRefs);
    if (valErr.HasError()) {
        ctx.batch.LatchExternalError(valErr);
        ctx.world->LatchFirstError(valErr);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::PresSpinePlayTrack,
                           static_cast<uint32_t>(kScriptPresentationCmdWireBytes), opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageSpineMixRule(rule));
}
bool PresSpineSetMixRuleFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t fromAnimKey,
                           uint64_t toAnimKey, float durationSec) {
    return SubmitSpineMixRule(ctx, targetLocalRef, 0u, 0u, fromAnimKey, toAnimKey, durationSec);
}
bool PresSpineSetMixRuleByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t fromAnimKey,
                                 uint64_t toAnimKey, float durationSec) {
    return SubmitSpineMixRule(ctx, 0u, uuidHi, uuidLo, fromAnimKey, toAnimKey, durationSec);
}
bool SubmitSpineEventVfx(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t uuidHi, uint64_t uuidLo,
                         uint64_t eventKey, uint64_t vfxAssetGuid, uint64_t socketKey, uint32_t burstCount,
                         uint32_t tintRgba, float scale) noexcept {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (eventKey == 0u || eventKey > UINT32_MAX || socketKey > UINT32_MAX) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 2u);
        return false;
    }
    ScriptSpineEventVfxRuleCmd rule{};
    rule.actorUuid = ScriptEntityUuid{uuidHi, uuidLo};
    rule.targetLocalRef = targetLocalRef;
    rule.eventKey = static_cast<uint32_t>(eventKey);
    rule.vfxAssetGuid = vfxAssetGuid;
    rule.socketKey = static_cast<uint32_t>(socketKey);
    rule.burstCount = burstCount;
    rule.tintRgba = tintRgba;
    rule.scale = scale;
    const auto valErr = ValidateSpineEventVfxRuleCmd(rule, nextOp, ctx.batch.createdLocalRefs);
    if (valErr.HasError()) {
        ctx.batch.LatchExternalError(valErr);
        ctx.world->LatchFirstError(valErr);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::PresEffectBurst,
                           static_cast<uint32_t>(kScriptPresentationCmdWireBytes), opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->StageSpineEventVfxRule(rule));
}
bool PresSpineBindEventVfxFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t eventKey,
                             uint64_t vfxAssetGuid, uint64_t socketKey, uint32_t burstCount, uint32_t tintRgba,
                             float scale) {
    return SubmitSpineEventVfx(ctx, targetLocalRef, 0u, 0u, eventKey, vfxAssetGuid, socketKey, burstCount, tintRgba,
                               scale);
}
bool PresSpineBindEventVfxByUuidFn(ScriptWorldBridgeCtx& ctx, uint64_t uuidHi, uint64_t uuidLo, uint64_t eventKey,
                                   uint64_t vfxAssetGuid, uint64_t socketKey, uint32_t burstCount, uint32_t tintRgba,
                                   float scale) {
    return SubmitSpineEventVfx(ctx, 0u, uuidHi, uuidLo, eventKey, vfxAssetGuid, socketKey, burstCount, tintRgba, scale);
}
uint32_t SpineAnimEventCountFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const uint32_t n = ctx.world->SpineAnimationEventCount();
    return n < 64u ? n : 64u;
}
bool ResolveSpineAnimEvent(ScriptWorldBridgeCtx& ctx, uint32_t index, ScriptSpineAnimEventSummary& out) noexcept {
    out = ScriptSpineAnimEventSummary{};
    if (ctx.world == nullptr) {
        return false;
    }
    if (index >= 64u || !ctx.world->ReadSpineAnimationEventAt(index, out)) {
        const uint32_t nextOp = ctx.batch.totalOps + 1u;
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 60u);
        return false;
    }
    return true;
}
uint64_t SpineAnimEventActorUuidHiFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.actorUuid.high : 0u;
}
uint64_t SpineAnimEventActorUuidLoFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.actorUuid.low : 0u;
}
uint32_t SpineAnimEventKeyFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.eventKey : 0u;
}
uint32_t SpineAnimEventTrackFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.trackIndex : 0u;
}
int32_t SpineAnimEventIntValueFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.intValue : 0;
}
float SpineAnimEventFloatValueFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.floatValue : 0.0f;
}
float SpineAnimEventTimeSecFn(ScriptWorldBridgeCtx& ctx, uint32_t index) {
    ScriptSpineAnimEventSummary ev{};
    return ResolveSpineAnimEvent(ctx, index, ev) ? ev.eventTimeSec : 0.0f;
}
bool PresTimeSetRateFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t timeDomain, float rate) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTimeSetRate;
    c.targetLocalRef = targetLocalRef;
    c.u32A = timeDomain;
    c.f0 = rate;
    return SubmitPresBool(ctx, c);
}
bool PresTimePauseFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t timeDomain, bool paused) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTimePause;
    c.targetLocalRef = targetLocalRef;
    c.u32A = timeDomain;
    c.flags = paused ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool PresTimeRestartFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t timeDomain) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTimeRestart;
    c.targetLocalRef = targetLocalRef;
    c.u32A = timeDomain;
    return SubmitPresBool(ctx, c);
}
bool PresTimeSubscribeFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t eventKey,
                         uint64_t subKey, uint32_t playGen) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTimeSubscribe;
    c.targetLocalRef = targetLocalRef;
    c.keyA = eventKey;
    c.keyB = subKey;
    c.u32A = playGen;
    return SubmitPresBool(ctx, c);
}

// Family 3: Property & Draw (36..49)
bool PresMaterialSetParamFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t matSlotId,
                            uint64_t paramId, uint32_t valType, float v0, float v1, float v2, float v3) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresMaterialSetParam;
    c.targetLocalRef = targetLocalRef;
    c.u32A = matSlotId;
    c.u32B = valType;
    c.keyB = paramId;
    c.f0 = v0;
    c.f1 = v1;
    c.f2 = v2;
    c.f3 = v3;
    return SubmitPresBool(ctx, c);
}
bool PresMaterialClearParamFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t matSlotId, uint64_t paramId) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresMaterialClearParam;
    c.targetLocalRef = targetLocalRef;
    c.u32A = matSlotId;
    c.keyB = paramId;
    return SubmitPresBool(ctx, c);
}
uint32_t PresTweenSequenceFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey,
                             uint64_t propId, float fromVal, float toVal, float durationSec,
                             uint32_t easeKind, uint32_t timeDomain) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTweenSequence;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.keyB = propId;
    c.u32A = timeDomain;
    c.u32B = easeKind;
    c.f0 = fromVal;
    c.f1 = toVal;
    c.f2 = durationSec;
    bool ok = false;
    return SubmitPresCmd(ctx, c, ok);
}
bool SubmitTweenControl(ScriptWorldBridgeCtx& ctx, uint32_t tweenLocalRef, uint64_t tweenHandle,
                        uint32_t playGen, uint32_t action, float seekSec) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTweenControl;
    c.targetLocalRef = tweenLocalRef;
    c.keyA = tweenHandle;
    c.u32A = playGen;
    c.u32B = action;
    c.f3 = seekSec;
    return SubmitPresBool(ctx, c);
}
bool PresTweenControlFn(ScriptWorldBridgeCtx& ctx, uint32_t tweenLocalRef, uint32_t playGen,
                        uint32_t action, float seekSec) {
    return SubmitTweenControl(ctx, tweenLocalRef, 0u, playGen, action, seekSec);
}
bool PresTweenControlHandleFn(ScriptWorldBridgeCtx& ctx, uint64_t tweenHandle, uint32_t playGen,
                              uint32_t action, float seekSec) {
    return SubmitTweenControl(ctx, 0u, tweenHandle, playGen, action, seekSec);
}
bool PresGeometrySetPointsFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey,
                             uint32_t pointCount, float width) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresGeometrySetPoints;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.u32C = pointCount;
    c.f3 = width;
    return SubmitPresBool(ctx, c);
}
bool PresGeometryAttachEndpointsFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey,
                                   uint32_t startLocalRef, uint32_t endLocalRef) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresGeometryAttachEndpoints;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.secondaryLocalRef = startLocalRef;
    c.auxLocalRef = endLocalRef;
    return SubmitPresBool(ctx, c);
}
bool PresDrawBeginFn(ScriptWorldBridgeCtx& ctx, uint32_t cameraId, int32_t layerOrder) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresDrawBegin;
    c.u32A = cameraId;
    c.i32A = layerOrder;
    return SubmitPresBool(ctx, c);
}
bool PresDrawSectorFn(ScriptWorldBridgeCtx& ctx, float x, float y, float radius, float facingRad,
                      float angleRad, uint32_t colorRgba, uint32_t segments) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresDrawSector;
    c.f0 = x;
    c.f1 = y;
    c.f2 = radius;
    c.f3 = facingRad;
    c.valueBits = static_cast<uint64_t>(nova::presentation::contract::F32ToBits(angleRad));
    c.u32B = colorRgba;
    c.u32C = segments;
    return SubmitPresBool(ctx, c);
}
bool PresDrawPolylineFn(ScriptWorldBridgeCtx& ctx, float x0, float y0, float x1, float y1,
                        float width, uint32_t colorRgba) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresDrawPolyline;
    c.f0 = x0;
    c.f1 = y0;
    c.f2 = x1;
    c.f3 = width;
    c.valueBits = static_cast<uint64_t>(nova::presentation::contract::F32ToBits(y1));
    c.u32C = colorRgba;
    return SubmitPresBool(ctx, c);
}
bool PresDrawEndFn(ScriptWorldBridgeCtx& ctx) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresDrawEnd;
    return SubmitPresBool(ctx, c);
}
bool PresMaskPushFn(ScriptWorldBridgeCtx& ctx, uint32_t canvasId, uint32_t maskLocalRef,
                    float softEdge, bool inverted) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresMaskPush;
    c.u32A = canvasId;
    c.targetLocalRef = maskLocalRef;
    c.f2 = softEdge;
    c.flags = inverted ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool PresMaskBindFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t maskAssetGuid) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresMaskBind;
    c.targetLocalRef = targetLocalRef;
    c.assetGuid = maskAssetGuid;
    return SubmitPresBool(ctx, c);
}
bool PresMaskPopFn(ScriptWorldBridgeCtx& ctx, uint32_t canvasId) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresMaskPop;
    c.u32A = canvasId;
    return SubmitPresBool(ctx, c);
}
bool PresQualityRequestTierFn(ScriptWorldBridgeCtx& ctx, uint32_t tierId) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
    c.u32C = tierId;
    return SubmitPresBool(ctx, c);
}

// Family 4: Camera, RT & UI (50..58)
bool PresCameraFollowFn(ScriptWorldBridgeCtx& ctx, uint32_t cameraId, uint32_t targetLocalRef, float damping) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresCameraFollow;
    c.u32A = cameraId;
    c.targetLocalRef = targetLocalRef;
    c.f0 = damping;
    return SubmitPresBool(ctx, c);
}
bool PresCameraShakeFn(ScriptWorldBridgeCtx& ctx, uint32_t cameraId, float amplitude, float durationSec) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresCameraShake;
    c.u32A = cameraId;
    c.f0 = amplitude;
    c.f1 = durationSec;
    return SubmitPresBool(ctx, c);
}
bool PresCameraParallaxFn(ScriptWorldBridgeCtx& ctx, uint32_t layerId, uint32_t cameraId, float factorX, float factorY) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresCameraParallax;
    c.u32A = cameraId;
    c.u32C = layerId;
    c.f0 = factorX;
    c.f1 = factorY;
    return SubmitPresBool(ctx, c);
}
uint32_t PresTargetCreateFn(ScriptWorldBridgeCtx& ctx, uint32_t width, uint32_t height, uint32_t format, uint64_t scopeId) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTargetCreate;
    c.u32A = width;
    c.u32B = height;
    c.u32C = format;
    c.keyA = scopeId;
    bool ok = false;
    return SubmitPresCmd(ctx, c, ok);
}
bool PresTargetRouteFn(ScriptWorldBridgeCtx& ctx, uint32_t cameraId, uint32_t rootLocalRef, uint32_t targetLocalRef) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTargetRoute;
    c.u32A = cameraId;
    c.targetLocalRef = rootLocalRef;
    c.secondaryLocalRef = targetLocalRef;
    return SubmitPresBool(ctx, c);
}
bool PresTargetReadAsyncFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t requestTag) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTargetReadAsync;
    c.targetLocalRef = targetLocalRef;
    c.valueBits = requestTag;
    return SubmitPresBool(ctx, c);
}
bool PresUiBindImageFn(ScriptWorldBridgeCtx& ctx, uint64_t winLeaseId, uint64_t slotKey,
                       uint32_t targetLocalRef, uint32_t bindGen) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresUiBindImage;
    c.keyA = winLeaseId;
    c.keyB = slotKey;
    c.targetLocalRef = targetLocalRef;
    c.u32B = bindGen;
    return SubmitPresBool(ctx, c);
}
bool PresUiBindVisualFn(ScriptWorldBridgeCtx& ctx, uint64_t winLeaseId, uint64_t slotKey,
                        uint32_t visualLocalRef, uint32_t bindGen) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresUiBindVisual;
    c.keyA = winLeaseId;
    c.keyB = slotKey;
    c.targetLocalRef = visualLocalRef;
    c.u32B = bindGen;
    return SubmitPresBool(ctx, c);
}
bool PresUiUnbindFn(ScriptWorldBridgeCtx& ctx, uint64_t winLeaseId, uint64_t slotKey, uint32_t bindGen) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresUiUnbind;
    c.keyA = winLeaseId;
    c.keyB = slotKey;
    c.u32B = bindGen;
    return SubmitPresBool(ctx, c);
}
bool PresUiBindDeclaredVisualFn(ScriptWorldBridgeCtx& ctx, uint64_t windowKey, uint64_t slotKey,
                                uint32_t visualLocalRef) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresUiBindVisual;
    c.flags = 1u;
    c.keyA = windowKey;
    c.keyB = slotKey;
    c.targetLocalRef = visualLocalRef;
    return SubmitPresBool(ctx, c);
}
bool PresUiUnbindDeclaredFn(ScriptWorldBridgeCtx& ctx, uint64_t windowKey, uint64_t slotKey) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresUiUnbind;
    c.flags = 1u;
    c.keyA = windowKey;
    c.keyB = slotKey;
    return SubmitPresBool(ctx, c);
}

// Family 5: Stop & Recycle (59..64)
bool PresEffectDetachFn(ScriptWorldBridgeCtx& ctx, uint32_t instLocalRef, uint32_t playGen, bool keepWorld) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresEffectDetach;
    c.targetLocalRef = instLocalRef;
    c.u32A = playGen;
    c.flags = keepWorld ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool SubmitEffectControl(ScriptWorldBridgeCtx& ctx, ScriptUnifiedOpCode opcode, uint32_t instLocalRef,
                         uint64_t instHandle, uint32_t playGen, bool keepTail) {
    ScriptPresentationCmd c{};
    c.opcode = opcode;
    c.targetLocalRef = instLocalRef;
    c.keyA = instHandle;
    c.u32A = playGen;
    c.flags = keepTail ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool PresEffectStopEmissionFn(ScriptWorldBridgeCtx& ctx, uint32_t instLocalRef, uint32_t playGen, bool keepTail) {
    return SubmitEffectControl(ctx, ScriptUnifiedOpCode::PresEffectStopEmission, instLocalRef, 0u, playGen, keepTail);
}
bool PresEffectStopEmissionHandleFn(ScriptWorldBridgeCtx& ctx, uint64_t instHandle, uint32_t playGen, bool keepTail) {
    return SubmitEffectControl(ctx, ScriptUnifiedOpCode::PresEffectStopEmission, 0u, instHandle, playGen, keepTail);
}
bool PresEffectReleaseFn(ScriptWorldBridgeCtx& ctx, uint32_t instLocalRef, uint32_t playGen) {
    return SubmitEffectControl(ctx, ScriptUnifiedOpCode::PresEffectRelease, instLocalRef, 0u, playGen, false);
}
bool PresEffectReleaseHandleFn(ScriptWorldBridgeCtx& ctx, uint64_t instHandle, uint32_t playGen) {
    return SubmitEffectControl(ctx, ScriptUnifiedOpCode::PresEffectRelease, 0u, instHandle, playGen, false);
}
bool PresGeometryStopSamplingFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint64_t compLocalKey, bool keepTail) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresGeometryStopSampling;
    c.targetLocalRef = targetLocalRef;
    c.keyA = compLocalKey;
    c.flags = keepTail ? 1u : 0u;
    return SubmitPresBool(ctx, c);
}
bool PresTargetReleaseFn(ScriptWorldBridgeCtx& ctx, uint32_t targetLocalRef, uint32_t deviceGen) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresTargetRelease;
    c.targetLocalRef = targetLocalRef;
    c.u32A = deviceGen;
    return SubmitPresBool(ctx, c);
}
bool PresScopeRetireFn(ScriptWorldBridgeCtx& ctx, uint64_t scopeId, uint32_t scopeGen) {
    ScriptPresentationCmd c{};
    c.opcode = ScriptUnifiedOpCode::PresScopeRetire;
    c.keyA = scopeId;
    c.u32A = scopeGen;
    return SubmitPresBool(ctx, c);
}

// --- Wave 11: Spatial 2D Queries & Camera2D Feel Controls (Wave 10 IScriptWorldContext parity) ---
uint32_t WorldQueryCountInRectFn(ScriptWorldBridgeCtx& ctx, float minX, float minY, float maxX, float maxY) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    const float w = maxX - minX;
    const float h = maxY - minY;
    const Rect2 rect(Vec2(minX, minY), Vec2(w, h));
    if (!isfinite(minX) || !isfinite(minY) || !isfinite(maxX) || !isfinite(maxY) || maxX < minX || maxY < minY ||
        !rect.IsFinite()) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return 0u;
    }
    const Result<ScriptSpatialQueryResult> res =
        ctx.world->QueryEntitiesInRect(rect, Span<ScriptEntityRef>{}, ScriptSpatialQueryFilter{});
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return 0u;
    }
    return res.Value().totalMatched;
}

uint32_t WorldQueryCountInRadiusFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float radius) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(cx) || !isfinite(cy) || !ValidateNonNegativeFinite(radius)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return 0u;
    }
    const Result<ScriptSpatialQueryResult> res =
        ctx.world->QueryEntitiesInRadius(Vec2(cx, cy), radius, Span<ScriptEntityRef>{}, ScriptSpatialQueryFilter{});
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return 0u;
    }
    return res.Value().totalMatched;
}

int32_t ResolveNearestEntitySnapshotIndex(ScriptWorldBridgeCtx& ctx, ScriptEntityUuid target) noexcept {
    if (ctx.world == nullptr || !target.IsValid()) {
        return -1;
    }
    if (ctx.hasCachedEntity && ctx.cachedEntity.alive && ctx.cachedEntity.uuid == target) {
        return static_cast<int32_t>(ctx.cachedEntityIndex);
    }
    const uint32_t count = ctx.world->EntityCount();
    int32_t fallbackIdx = -1;
    for (uint32_t i = 0u; i < count; ++i) {
        Result<ScriptEntitySnapshot> snap = ctx.world->ReadEntityAt(i);
        if (snap.IsOk() && snap.Value().uuid == target) {
            if (snap.Value().alive) {
                ctx.cachedEntityIndex = i;
                ctx.cachedEntity = snap.Value();
                ctx.hasCachedEntity = true;
                return static_cast<int32_t>(i);
            }
            if (fallbackIdx < 0) {
                fallbackIdx = static_cast<int32_t>(i);
            }
        }
    }
    return fallbackIdx;
}

bool ExecuteWorldFindNearestEntity(ScriptWorldBridgeCtx& ctx, float cx, float cy, float maxRadius) noexcept {
    ctx.nearestEntity.Reset();
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(cx) || !isfinite(cy) || !ValidateNonNegativeFinite(maxRadius)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return false;
    }
    const Result<Optional<ScriptNearestEntityMatch>> res =
        ctx.world->FindNearestEntity(Vec2(cx, cy), maxRadius, ScriptSpatialQueryFilter{});
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return false;
    }
    if (!res.Value().HasValue()) {
        return false;
    }
    const ScriptNearestEntityMatch& match = res.Value().Value();
    ctx.nearestEntity.hit = true;
    ctx.nearestEntity.worldKey = match.ref.worldKey != 0u ? match.ref.worldKey : ctx.stepInfo.worldKey;
    ctx.nearestEntity.uuid = match.uuid;
    ctx.nearestEntity.entityIndex = ResolveNearestEntitySnapshotIndex(ctx, match.uuid);
    ctx.nearestEntity.distanceSquared = match.distanceSquared;
    return true;
}

bool WorldFindNearestEntityUuidFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float maxRadius) {
    return ExecuteWorldFindNearestEntity(ctx, cx, cy, maxRadius);
}

uint64_t WorldFindNearestEntityFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float maxRadius) {
    if (!ExecuteWorldFindNearestEntity(ctx, cx, cy, maxRadius)) {
        return 0u;
    }
    return ctx.nearestEntity.uuid.low;
}

bool WorldNearestEntityHitFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.nearestEntity.hit;
}

uint64_t WorldNearestEntityUuidHiFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.nearestEntity.hit ? ctx.nearestEntity.uuid.high : 0u;
}

uint64_t WorldNearestEntityUuidLoFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.nearestEntity.hit ? ctx.nearestEntity.uuid.low : 0u;
}

uint64_t WorldNearestEntityWorldKeyFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.nearestEntity.hit ? ctx.nearestEntity.worldKey : 0u;
}

int32_t WorldNearestEntityIndexFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.nearestEntity.hit ? ctx.nearestEntity.entityIndex : -1;
}

uint32_t WorldQueryCountInRectFilteredFn(ScriptWorldBridgeCtx& ctx, float minX, float minY, float maxX, float maxY,
                                         uint32_t layerMask, bool activeOnly, uint32_t boundsMode) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    const float w = maxX - minX;
    const float h = maxY - minY;
    const Rect2 rect(Vec2(minX, minY), Vec2(w, h));
    if (!isfinite(minX) || !isfinite(minY) || !isfinite(maxX) || !isfinite(maxY) || maxX < minX || maxY < minY ||
        !rect.IsFinite() || boundsMode > static_cast<uint32_t>(ScriptSpatialBoundsMode::EntityBounds)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return 0u;
    }
    ScriptSpatialQueryFilter filter{};
    filter.layerMask = layerMask;
    filter.activeOnly = activeOnly;
    filter.boundsMode = static_cast<ScriptSpatialBoundsMode>(boundsMode);
    const Result<ScriptSpatialQueryResult> res =
        ctx.world->QueryEntitiesInRect(rect, Span<ScriptEntityRef>{}, filter);
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return 0u;
    }
    return res.Value().totalMatched;
}

uint32_t WorldQueryCountInRadiusFilteredFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float radius,
                                           uint32_t layerMask, bool activeOnly, uint32_t boundsMode) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(cx) || !isfinite(cy) || !ValidateNonNegativeFinite(radius) ||
        boundsMode > static_cast<uint32_t>(ScriptSpatialBoundsMode::EntityBounds)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return 0u;
    }
    ScriptSpatialQueryFilter filter{};
    filter.layerMask = layerMask;
    filter.activeOnly = activeOnly;
    filter.boundsMode = static_cast<ScriptSpatialBoundsMode>(boundsMode);
    const Result<ScriptSpatialQueryResult> res =
        ctx.world->QueryEntitiesInRadius(Vec2(cx, cy), radius, Span<ScriptEntityRef>{}, filter);
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return 0u;
    }
    return res.Value().totalMatched;
}

bool WorldFindNearestEntityFilteredFn(ScriptWorldBridgeCtx& ctx, float cx, float cy, float maxRadius,
                                      uint32_t layerMask, bool activeOnly, uint32_t boundsMode) {
    ctx.nearestEntity.Reset();
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(cx) || !isfinite(cy) || !ValidateNonNegativeFinite(maxRadius) ||
        boundsMode > static_cast<uint32_t>(ScriptSpatialBoundsMode::EntityBounds)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return false;
    }
    ScriptSpatialQueryFilter filter{};
    filter.layerMask = layerMask;
    filter.activeOnly = activeOnly;
    filter.boundsMode = static_cast<ScriptSpatialBoundsMode>(boundsMode);
    const Result<Optional<ScriptNearestEntityMatch>> res =
        ctx.world->FindNearestEntity(Vec2(cx, cy), maxRadius, filter);
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return false;
    }
    if (!res.Value().HasValue()) {
        return false;
    }
    const ScriptNearestEntityMatch& match = res.Value().Value();
    ctx.nearestEntity.hit = true;
    ctx.nearestEntity.worldKey = match.ref.worldKey != 0u ? match.ref.worldKey : ctx.stepInfo.worldKey;
    ctx.nearestEntity.uuid = match.uuid;
    ctx.nearestEntity.entityIndex = ResolveNearestEntitySnapshotIndex(ctx, match.uuid);
    ctx.nearestEntity.distanceSquared = match.distanceSquared;
    return true;
}

bool WorldFindNearestEntityFilteredUuidFn(ScriptWorldBridgeCtx& ctx, float cx, float cy,
                                          uint32_t layerMask, bool activeOnly, uint32_t boundsMode) {
    ctx.nearestEntity.Reset();
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(cx) || !isfinite(cy) || boundsMode > static_cast<uint32_t>(ScriptSpatialBoundsMode::EntityBounds)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 55u);
        return false;
    }
    ScriptSpatialQueryFilter filter{};
    filter.layerMask = layerMask;
    filter.activeOnly = activeOnly;
    filter.boundsMode = static_cast<ScriptSpatialBoundsMode>(boundsMode);
    const Result<Optional<ScriptNearestEntityMatch>> res = ctx.world->FindNearestEntity(Vec2(cx, cy), filter);
    if (res.IsErr()) {
        LatchBridgeFirstError(ctx, ErrorCodeToContractError(res.Code()),
                              nova::presentation::contract::ErrorStage::FixedStepPreflight, nextOp, 55u);
        return false;
    }
    if (!res.Value().HasValue()) {
        return false;
    }
    const ScriptNearestEntityMatch& match = res.Value().Value();
    ctx.nearestEntity.hit = true;
    ctx.nearestEntity.worldKey = match.ref.worldKey != 0u ? match.ref.worldKey : ctx.stepInfo.worldKey;
    ctx.nearestEntity.uuid = match.uuid;
    ctx.nearestEntity.entityIndex = ResolveNearestEntitySnapshotIndex(ctx, match.uuid);
    ctx.nearestEntity.distanceSquared = match.distanceSquared;
    return true;
}

float WorldNearestEntityDistSqFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.nearestEntity.hit ? ctx.nearestEntity.distanceSquared : 0.0f;
}

bool CameraConfigureShakeFn(ScriptWorldBridgeCtx& ctx, float maxOffsetX, float maxOffsetY, float maxRotationRad,
                            float traumaDecayPerSec, float frequencyHz, bool reducedMotion, uint32_t traumaCurve) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!ValidateNonNegativeFinite(maxOffsetX) || !ValidateNonNegativeFinite(maxOffsetY) ||
        !ValidateNonNegativeFinite(maxRotationRad) || !ValidateNonNegativeFinite(traumaDecayPerSec) ||
        !ValidatePositiveFinite(frequencyHz) ||
        (traumaCurve != static_cast<uint32_t>(ScriptCameraTraumaCurve::Quadratic) &&
         traumaCurve != static_cast<uint32_t>(ScriptCameraTraumaCurve::Cubic))) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 56u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 32u, opIdx)) {
        return false;
    }
    ScriptCameraShakeConfig cfg{};
    cfg.maxOffsetX = maxOffsetX;
    cfg.maxOffsetY = maxOffsetY;
    cfg.maxRotationRadians = maxRotationRad;
    cfg.traumaDecayPerSecond = traumaDecayPerSec;
    cfg.frequencyHz = frequencyHz;
    cfg.reducedMotion = reducedMotion;
    cfg.traumaCurve = static_cast<ScriptCameraTraumaCurve>(traumaCurve);
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->ConfigureCameraShake(cfg));
}

bool CameraConfigureFollowDeadzoneFn(ScriptWorldBridgeCtx& ctx, bool enabled, float dampingTauSec, float deadzoneHalfX,
                                     float deadzoneHalfY, float deadzoneSoftness, float lookaheadTime,
                                     float maxLookaheadDist, float lookaheadTauSec, uint64_t targetUuidHi,
                                     uint64_t targetUuidLo, bool teleportImmediate) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!isfinite(dampingTauSec) || !ValidateNonNegativeFinite(deadzoneHalfX) ||
        !ValidateNonNegativeFinite(deadzoneHalfY) || !ValidateNonNegativeFinite(deadzoneSoftness) ||
        !ValidateNonNegativeFinite(lookaheadTime) || !ValidateNonNegativeFinite(maxLookaheadDist) ||
        !isfinite(lookaheadTauSec)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 56u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 48u, opIdx)) {
        return false;
    }
    ScriptCameraFollowDeadzoneConfig cfg{};
    cfg.enabled = enabled;
    cfg.dampingTauSeconds = dampingTauSec;
    cfg.deadzoneHalfSize = Vec2(deadzoneHalfX, deadzoneHalfY);
    cfg.deadzoneSoftness = deadzoneSoftness;
    cfg.lookaheadTime = lookaheadTime;
    cfg.maxLookaheadDistance = maxLookaheadDist;
    cfg.lookaheadTauSeconds = lookaheadTauSec;
    cfg.targetEntityUuid = ScriptEntityUuid{targetUuidHi, targetUuidLo};
    cfg.teleportImmediate = teleportImmediate;
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->ConfigureCameraFollowDeadzone(cfg));
}

bool CameraSnapshotValidFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryCameraSnapshot().valid;
}
uint64_t CameraSnapshotGenerationFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().cameraGeneration : 0u;
}
float CameraSnapshotFixedXFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().fixedPosition.x : 0.0f;
}
float CameraSnapshotFixedYFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().fixedPosition.y : 0.0f;
}
float CameraSnapshotFixedZoomFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().fixedZoom : 1.0f;
}
float CameraSnapshotFixedRotationFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().fixedRotation : 0.0f;
}
float CameraSnapshotVisualXFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().visualPosition.x : 0.0f;
}
float CameraSnapshotVisualYFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().visualPosition.y : 0.0f;
}
float CameraSnapshotVisualZoomFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().visualZoom : 1.0f;
}
float CameraSnapshotShakeOffsetXFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().shakeOffset.x : 0.0f;
}
float CameraSnapshotShakeOffsetYFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().shakeOffset.y : 0.0f;
}
float CameraSnapshotShakeTraumaFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().shakeTrauma : 0.0f;
}
float CameraSnapshotShakeIntensityFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryCameraSnapshot().shakeIntensity : 0.0f;
}
bool CameraSnapshotFollowEnabledFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryCameraSnapshot().followEnabled;
}
bool CameraSnapshotReducedMotionFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryCameraSnapshot().reducedMotion;
}
bool CameraSnapshotPixelSnapFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryCameraSnapshot().pixelSnap;
}
bool CameraSnapshotClampToBoundsFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryCameraSnapshot().clampToBounds;
}

// --- Group 7: Read-Only UI Component State Feedback (1:1 NanoAOT parity) ---
char* UiStateThemeIdFn(const ScriptWorldBridgeCtx& ctx, das::Context* dasCtx, das::LineInfoArg* at) {
    if (ctx.world == nullptr) {
        return nullptr;
    }
    const ScriptUiStateFeedback fb = ctx.world->QueryUiStateFeedback();
    return AllocDasString(dasCtx, at, fb.ActiveThemeId());
}
uint64_t UiStateThemeGenerationFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryUiStateFeedback().themeGeneration : 0u;
}
uint32_t UiActiveToastCountFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->ActiveUiToastCount() : 0u;
}
uint32_t UiStateQueuedToastCountFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryUiStateFeedback().queuedToastCount : 0u;
}
uint32_t UiStateVirtualListCountFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->QueryUiStateFeedback().activeVirtualListCount : 0u;
}
bool UiStateHasPendingThemeSwitchFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryUiStateFeedback().hasPendingThemeSwitch;
}
bool UiStateHasActiveConfirmFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryUiStateFeedback().hasActiveConfirmDialog;
}
bool UiStateActiveConfirmArmedFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->QueryUiStateFeedback().activeConfirmArmed;
}
bool UiLastConfirmHasResultFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->LastUiConfirmResult().hasResult;
}
uint32_t UiLastConfirmOutcomeFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? static_cast<uint32_t>(ctx.world->LastUiConfirmResult().outcome) : 0u;
}
uint64_t UiLastConfirmRequestTagFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr ? ctx.world->LastUiConfirmResult().requestTag : 0u;
}
char* UiLastConfirmWindowIdFn(const ScriptWorldBridgeCtx& ctx, das::Context* dasCtx, das::LineInfoArg* at) {
    if (ctx.world == nullptr) {
        return nullptr;
    }
    const ScriptUiConfirmResultFeedback cf = ctx.world->LastUiConfirmResult();
    return AllocDasString(dasCtx, at, cf.WindowId());
}
bool UiLastConfirmGuardBlockedFn(const ScriptWorldBridgeCtx& ctx) {
    return ctx.world != nullptr && ctx.world->LastUiConfirmResult().guardBlockedPrematureConfirm;
}
bool UiVirtualListExistsFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    return ctx.world != nullptr && ctx.world->QueryUiVirtualListRange(SafeView(listId)).IsOk();
}
uint32_t UiVirtualListTotalCountFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().totalItemCount : 0u;
}
uint32_t UiVirtualListFirstVisibleFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().firstVisible : 0u;
}
uint32_t UiVirtualListVisibleCountFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().visibleCount : 0u;
}
int32_t UiVirtualListSelectedIndexFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return -1;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().selectedItemIndex : -1;
}
uint64_t UiVirtualListSelectedKeyFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return 0u;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().selectedItemKey : 0u;
}
float UiVirtualListScrollOffsetFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return 0.0f;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().scrollOffsetPx : 0.0f;
}
float UiVirtualListMaxScrollOffsetFn(const ScriptWorldBridgeCtx& ctx, const char* listId) {
    if (ctx.world == nullptr) {
        return 0.0f;
    }
    const auto res = ctx.world->QueryUiVirtualListRange(SafeView(listId));
    return res.IsOk() ? res.Value().maxScrollOffsetPx : 0.0f;
}

bool CameraAddTraumaFn(ScriptWorldBridgeCtx& ctx, float amount) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!ValidateNonNegativeFinite(amount)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 7u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->AddCameraTrauma(amount));
}

bool CameraSetWorldBoundsFn(ScriptWorldBridgeCtx& ctx, float minX, float minY, float maxX, float maxY) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    const float w = maxX - minX;
    const float h = maxY - minY;
    const Rect2 bounds(Vec2(minX, minY), Vec2(w, h));
    if (!isfinite(minX) || !isfinite(minY) || !isfinite(maxX) || !isfinite(maxY) || maxX < minX || maxY < minY ||
        !bounds.IsFinite()) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 7u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->SetCameraWorldBounds(bounds, true));
}

bool CameraSetPixelSnapFn(ScriptWorldBridgeCtx& ctx, float pixelsPerUnit) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!ValidateNonNegativeFinite(pixelsPerUnit)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 7u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->SetCameraPixelSnap(pixelsPerUnit > 0.0f, pixelsPerUnit));
}

bool CameraResetShakeFn(ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->ResetCameraShake());
}

// --- Wave 12: Hitstop, Time-Scale, Haptics & Input Buffer/Combo Queries (1:1 NanoAOT parity) ---
bool GameplayTriggerHitstopFn(ScriptWorldBridgeCtx& ctx, float durationSec) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!ValidateNonNegativeFinite(durationSec) || durationSec > IScriptWorldContext::kMaxHitstopSec) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 57u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->TriggerHitstop(durationSec));
}

bool GameplaySetTimeScaleFn(ScriptWorldBridgeCtx& ctx, float scale) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (!ValidateNonNegativeFinite(scale) || scale > IScriptWorldContext::kMaxTimeScale) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 57u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->SetTimeScale(scale));
}

bool HapticsPulseFn(ScriptWorldBridgeCtx& ctx, uint32_t padIndex, float lowFreq, float highFreq, uint32_t durationMs) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return false;
    }
    const uint32_t nextOp = ctx.batch.totalOps + 1u;
    if (padIndex >= IScriptWorldContext::kMaxGamepadSlots || !ValidateNonNegativeFinite(lowFreq) ||
        !ValidateNonNegativeFinite(highFreq)) {
        LatchBridgeFirstError(ctx, nova::presentation::contract::ContractError::InvalidArgument,
                              nova::presentation::contract::ErrorStage::SemanticValidate, nextOp, 58u);
        return false;
    }
    uint32_t opIdx = 0u;
    if (!BeginBridgeCoreOp(ctx, ScriptUnifiedOpCode::StageCameraRequest, 24u, opIdx)) {
        return false;
    }
    return FinishBridgeCoreOp(ctx, opIdx, ctx.world->TriggerHapticsPulse(padIndex, lowFreq, highFreq, durationMs));
}

bool InputConsumeBufferedFn(ScriptWorldBridgeCtx& ctx, uint64_t actionId) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError ||
        actionId == 0u) {
        return false;
    }
    return ctx.world->ConsumeBufferedAction(actionId);
}

bool InputHasComboMatchFn(const ScriptWorldBridgeCtx& ctx, uint64_t comboId) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError ||
        comboId == 0u) {
        return false;
    }
    return ctx.world->HasComboMatch(comboId);
}

uint32_t InputBufferedActionCountFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t n = ctx.world->BufferedActionCount();
    return n < 64u ? n : 64u;
}

uint64_t InputBufferedActionIdAtFn(const ScriptWorldBridgeCtx& ctx, uint32_t index) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError || index >= 64u) {
        return 0u;
    }
    return ctx.world->BufferedActionIdAt(index);
}

uint32_t InputActiveComboMatchCountFn(const ScriptWorldBridgeCtx& ctx) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError) {
        return 0u;
    }
    const uint32_t n = ctx.world->ActiveComboMatchCount();
    return n < 16u ? n : 16u;
}

uint64_t InputActiveComboMatchIdAtFn(const ScriptWorldBridgeCtx& ctx, uint32_t index) {
    if (ctx.world == nullptr || ctx.batch.errorLatch.HasError() || ctx.world->ErrorLatch().hasError || index >= 16u) {
        return 0u;
    }
    return ctx.world->ActiveComboMatchIdAt(index);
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
        das::addConstant<int32_t>(*this, "SCRIPT_CLOCK_FIXED", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_CLOCK_VISUAL", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_CLOCK_UI", 3);
        das::addConstant<int32_t>(*this, "SCRIPT_CLOCK_INSTANCE", 4);
        das::addConstant<int32_t>(*this, "SCRIPT_TWEEN_PAUSE", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_TWEEN_SEEK", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_TWEEN_STOP", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_TWEEN_COMPLETE", 3);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_NONE", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_STAGED", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_PENDING", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_READY", 3);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_FAILED", 4);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_CANCELED", 5);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_STALE", 6);
        das::addConstant<int32_t>(*this, "SCRIPT_RECEIPT_PUBLISHED", 7);

        // ContractError / nova::ErrorCode 0..28 named constants (1:1 with error.hpp & tickets.hpp).
        static_assert(static_cast<int32_t>(ErrorCode::Ok) == 0);
        static_assert(static_cast<int32_t>(ErrorCode::BufferTooSmall) == 28);
        static_assert(static_cast<int32_t>(nova::presentation::contract::ContractError::BufferTooSmall) == 28);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_OK", 0);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INVALID_ARGUMENT", 1);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_NOT_FOUND", 2);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_ALREADY_EXISTS", 3);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_OUT_OF_CAPACITY", 4);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_CYCLIC_DEPENDENCY", 5);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_MISSING_DEPENDENCY", 6);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INVALID_HANDLE", 7);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INVALID_STATE", 8);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_VERSION_MISMATCH", 9);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_COMPILE_FAILED", 10);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_IO_ERROR", 11);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_UNSUPPORTED_PLATFORM", 12);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_DEVICE_LOST", 13);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_SURFACE_LOST", 14);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INTERNAL_ERROR", 15);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_CANCELED", 16);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_QUOTA_EXCEEDED", 17);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INCOMPATIBLE_CONTENT", 18);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_OUT_OF_MEMORY", 19);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_SIZE_OVERFLOW", 20);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INVALID_ALIGNMENT", 21);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_CROSS_CONTEXT", 22);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_DUPLICATE_KEY", 23);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_INVALID_ENCODING", 24);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_OVERFLOW", 25);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_SINGULAR_MATRIX", 26);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_STALE_LEASE", 27);
        das::addConstant<int32_t>(*this, "SCRIPT_ERR_BUFFER_TOO_SMALL", 28);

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
        das::addExtern<DAS_BIND_FUN(InputDeclaredActionCountFn)>(*this, lib, "input_declared_action_count", rd, "InputDeclaredActionCountFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtIdFn)>(*this, lib, "input_read_action_at_id", rd, "InputReadActionAtIdFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtXFn)>(*this, lib, "input_read_action_at_x", rd, "InputReadActionAtXFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtYFn)>(*this, lib, "input_read_action_at_y", rd, "InputReadActionAtYFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtHeldFn)>(*this, lib, "input_read_action_at_held", rd, "InputReadActionAtHeldFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtJustPressedFn)>(*this, lib, "input_read_action_at_just_pressed", rd, "InputReadActionAtJustPressedFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtJustReleasedFn)>(*this, lib, "input_read_action_at_just_released", rd, "InputReadActionAtJustReleasedFn");
        das::addExtern<DAS_BIND_FUN(InputReadActionAtBufferedFn)>(*this, lib, "input_read_action_at_buffered", rd, "InputReadActionAtBufferedFn");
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
        das::addExtern<DAS_BIND_FUN(UiActionEventSequenceFn)>(*this, lib, "ui_action_event_sequence", rd, "UiActionEventSequenceFn");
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
        das::addExtern<DAS_BIND_FUN(EntityWorldScaleXFn)>(*this, lib, "entity_world_scale_x", rd, "EntityWorldScaleXFn");
        das::addExtern<DAS_BIND_FUN(EntityWorldScaleYFn)>(*this, lib, "entity_world_scale_y", rd, "EntityWorldScaleYFn");
        das::addExtern<DAS_BIND_FUN(EntityVxFn)>(*this, lib, "entity_vx", rd, "EntityVxFn");
        das::addExtern<DAS_BIND_FUN(EntityVyFn)>(*this, lib, "entity_vy", rd, "EntityVyFn");
        das::addExtern<DAS_BIND_FUN(EntityWidthFn)>(*this, lib, "entity_width", rd, "EntityWidthFn");
        das::addExtern<DAS_BIND_FUN(EntityHeightFn)>(*this, lib, "entity_height", rd, "EntityHeightFn");
        das::addExtern<DAS_BIND_FUN(EntityHpFn)>(*this, lib, "entity_hp", rd, "EntityHpFn");
        das::addExtern<DAS_BIND_FUN(EntityCustomFn)>(*this, lib, "entity_custom", rd, "EntityCustomFn");
        das::addExtern<DAS_BIND_FUN(EntityAliveFn)>(*this, lib, "entity_alive", rd, "EntityAliveFn");
        das::addExtern<DAS_BIND_FUN(EntityActiveFn)>(*this, lib, "entity_active", rd, "EntityActiveFn");
        das::addExtern<DAS_BIND_FUN(EntityLayerMaskFn)>(*this, lib, "entity_layer_mask", rd, "EntityLayerMaskFn");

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

        // Group 6 (P21): Unified Presentation Operation Table, Receipts & Generation.
        das::addExtern<DAS_BIND_FUN(WorldProgramGenerationFn)>(*this, lib, "world_program_generation", rd, "WorldProgramGenerationFn");
        das::addExtern<DAS_BIND_FUN(PresentationProtocolDigestFn)>(*this, lib, "presentation_protocol_digest", rd, "PresentationProtocolDigestFn");
        das::addExtern<DAS_BIND_FUN(FirstErrorOpIndexFn)>(*this, lib, "first_error_op_index", rd, "FirstErrorOpIndexFn");
        das::addExtern<DAS_BIND_FUN(FirstErrorCodeFn)>(*this, lib, "first_error_code", rd, "FirstErrorCodeFn");
        das::addExtern<DAS_BIND_FUN(PresActiveReceiptCountFn)>(*this, lib, "pres_active_receipt_count", rd, "PresActiveReceiptCountFn");
        das::addExtern<DAS_BIND_FUN(PresValidateTicketGenerationFn)>(*this, lib, "pres_validate_ticket_generation", rd, "PresValidateTicketGenerationFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptIdAtFn)>(*this, lib, "pres_receipt_id_at", rd, "PresReceiptIdAtFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptExistsFn)>(*this, lib, "pres_receipt_exists", rd, "PresReceiptExistsFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptStatusFn)>(*this, lib, "pres_receipt_status", rd, "PresReceiptStatusFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptErrorFn)>(*this, lib, "pres_receipt_error", rd, "PresReceiptErrorFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptHandleFn)>(*this, lib, "pres_receipt_handle", rd, "PresReceiptHandleFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptHandleKindFn)>(*this, lib, "pres_receipt_handle_kind", rd, "PresReceiptHandleKindFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptHandleGenerationFn)>(*this, lib, "pres_receipt_handle_generation", rd, "PresReceiptHandleGenerationFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptPlayGenFn)>(*this, lib, "pres_receipt_play_gen", rd, "PresReceiptPlayGenFn");
        das::addExtern<DAS_BIND_FUN(PresReceiptAckFn)>(*this, lib, "pres_receipt_ack", mod, "PresReceiptAckFn");

        das::addExtern<DAS_BIND_FUN(PresPrefabPrewarmFn)>(*this, lib, "pres_prefab_prewarm", mod, "PresPrefabPrewarmFn");
        das::addExtern<DAS_BIND_FUN(PresPrefabInstantiateFn)>(*this, lib, "pres_prefab_instantiate", mod, "PresPrefabInstantiateFn");
        das::addExtern<DAS_BIND_FUN(PresPrefabPatchFn)>(*this, lib, "pres_prefab_patch", mod, "PresPrefabPatchFn");
        das::addExtern<DAS_BIND_FUN(PresComponentAddFn)>(*this, lib, "pres_component_add", mod, "PresComponentAddFn");
        das::addExtern<DAS_BIND_FUN(PresComponentEnableFn)>(*this, lib, "pres_component_enable", mod, "PresComponentEnableFn");
        das::addExtern<DAS_BIND_FUN(PresComponentSetParentFn)>(*this, lib, "pres_component_set_parent", mod, "PresComponentSetParentFn");
        das::addExtern<DAS_BIND_FUN(PresComponentRemoveFn)>(*this, lib, "pres_component_remove", mod, "PresComponentRemoveFn");
        das::addExtern<DAS_BIND_FUN(PresSpriteBindFn)>(*this, lib, "pres_sprite_bind", mod, "PresSpriteBindFn");
        das::addExtern<DAS_BIND_FUN(PresOrderSetGroupFn)>(*this, lib, "pres_order_set_group", mod, "PresOrderSetGroupFn");
        das::addExtern<DAS_BIND_FUN(PresOrderInsertAtSlotFn)>(*this, lib, "pres_order_insert_at_slot", mod, "PresOrderInsertAtSlotFn");

        das::addExtern<DAS_BIND_FUN(PresEffectPlayFn)>(*this, lib, "pres_effect_play", mod, "PresEffectPlayFn");
        das::addExtern<DAS_BIND_FUN(PresEffectBurstFn)>(*this, lib, "pres_effect_burst", mod, "PresEffectBurstFn");
        das::addExtern<DAS_BIND_FUN(PresSpinePlayTrackFn)>(*this, lib, "pres_spine_play_track", mod, "PresSpinePlayTrackFn");
        das::addExtern<DAS_BIND_FUN(PresSpinePlayTrackByUuidFn)>(*this, lib, "pres_spine_play_track_by_uuid", mod, "PresSpinePlayTrackByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpinePlayTrackWithMixTableFn)>(*this, lib, "pres_spine_play_track_with_mix_table", mod, "PresSpinePlayTrackWithMixTableFn");
        das::addExtern<DAS_BIND_FUN(PresSpinePlayTrackWithMixTableByUuidFn)>(*this, lib, "pres_spine_play_track_with_mix_table_by_uuid", mod, "PresSpinePlayTrackWithMixTableByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSetSkinFn)>(*this, lib, "pres_spine_set_skin", mod, "PresSpineSetSkinFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSetSkinByUuidFn)>(*this, lib, "pres_spine_set_skin_by_uuid", mod, "PresSpineSetSkinByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSetCompositeSkinFn)>(*this, lib, "pres_spine_set_composite_skin", mod, "PresSpineSetCompositeSkinFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSetCompositeSkinByUuidFn)>(*this, lib, "pres_spine_set_composite_skin_by_uuid", mod, "PresSpineSetCompositeSkinByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpineBindSocketFn)>(*this, lib, "pres_spine_bind_socket", mod, "PresSpineBindSocketFn");
        das::addExtern<DAS_BIND_FUN(PresSpineBindSocketByUuidFn)>(*this, lib, "pres_spine_bind_socket_by_uuid", mod, "PresSpineBindSocketByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSplitSlotFn)>(*this, lib, "pres_spine_split_slot", mod, "PresSpineSplitSlotFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSplitSlotByUuidFn)>(*this, lib, "pres_spine_split_slot_by_uuid", mod, "PresSpineSplitSlotByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSetMixRuleFn)>(*this, lib, "pres_spine_set_mix_rule", mod, "PresSpineSetMixRuleFn");
        das::addExtern<DAS_BIND_FUN(PresSpineSetMixRuleByUuidFn)>(*this, lib, "pres_spine_set_mix_rule_by_uuid", mod, "PresSpineSetMixRuleByUuidFn");
        das::addExtern<DAS_BIND_FUN(PresSpineBindEventVfxFn)>(*this, lib, "pres_spine_bind_event_vfx", mod, "PresSpineBindEventVfxFn");
        das::addExtern<DAS_BIND_FUN(PresSpineBindEventVfxByUuidFn)>(*this, lib, "pres_spine_bind_event_vfx_by_uuid", mod, "PresSpineBindEventVfxByUuidFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventCountFn)>(*this, lib, "spine_anim_event_count", rd, "SpineAnimEventCountFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventActorUuidHiFn)>(*this, lib, "spine_anim_event_actor_uuid_hi", rd, "SpineAnimEventActorUuidHiFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventActorUuidLoFn)>(*this, lib, "spine_anim_event_actor_uuid_lo", rd, "SpineAnimEventActorUuidLoFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventKeyFn)>(*this, lib, "spine_anim_event_key", rd, "SpineAnimEventKeyFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventTrackFn)>(*this, lib, "spine_anim_event_track", rd, "SpineAnimEventTrackFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventIntValueFn)>(*this, lib, "spine_anim_event_int_value", rd, "SpineAnimEventIntValueFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventFloatValueFn)>(*this, lib, "spine_anim_event_float_value", rd, "SpineAnimEventFloatValueFn");
        das::addExtern<DAS_BIND_FUN(SpineAnimEventTimeSecFn)>(*this, lib, "spine_anim_event_time_sec", rd, "SpineAnimEventTimeSecFn");
        das::addExtern<DAS_BIND_FUN(PresTimeSetRateFn)>(*this, lib, "pres_time_set_rate", mod, "PresTimeSetRateFn");
        das::addExtern<DAS_BIND_FUN(PresTimePauseFn)>(*this, lib, "pres_time_pause", mod, "PresTimePauseFn");
        das::addExtern<DAS_BIND_FUN(PresTimeRestartFn)>(*this, lib, "pres_time_restart", mod, "PresTimeRestartFn");
        das::addExtern<DAS_BIND_FUN(PresTimeSubscribeFn)>(*this, lib, "pres_time_subscribe", mod, "PresTimeSubscribeFn");

        das::addExtern<DAS_BIND_FUN(PresMaterialSetParamFn)>(*this, lib, "pres_material_set_param", mod, "PresMaterialSetParamFn");
        das::addExtern<DAS_BIND_FUN(PresMaterialClearParamFn)>(*this, lib, "pres_material_clear_param", mod, "PresMaterialClearParamFn");
        das::addExtern<DAS_BIND_FUN(PresTweenSequenceFn)>(*this, lib, "pres_tween_sequence", mod, "PresTweenSequenceFn");
        das::addExtern<DAS_BIND_FUN(PresTweenControlFn)>(*this, lib, "pres_tween_control", mod, "PresTweenControlFn");
        das::addExtern<DAS_BIND_FUN(PresTweenControlHandleFn)>(*this, lib, "pres_tween_control_handle", mod,
                                                               "PresTweenControlHandleFn");
        das::addExtern<DAS_BIND_FUN(PresGeometrySetPointsFn)>(*this, lib, "pres_geometry_set_points", mod, "PresGeometrySetPointsFn");
        das::addExtern<DAS_BIND_FUN(PresGeometryAttachEndpointsFn)>(*this, lib, "pres_geometry_attach_endpoints", mod, "PresGeometryAttachEndpointsFn");
        das::addExtern<DAS_BIND_FUN(PresDrawBeginFn)>(*this, lib, "pres_draw_begin", mod, "PresDrawBeginFn");
        das::addExtern<DAS_BIND_FUN(PresDrawSectorFn)>(*this, lib, "pres_draw_sector", mod, "PresDrawSectorFn");
        das::addExtern<DAS_BIND_FUN(PresDrawPolylineFn)>(*this, lib, "pres_draw_polyline", mod, "PresDrawPolylineFn");
        das::addExtern<DAS_BIND_FUN(PresDrawEndFn)>(*this, lib, "pres_draw_end", mod, "PresDrawEndFn");
        das::addExtern<DAS_BIND_FUN(PresMaskPushFn)>(*this, lib, "pres_mask_push", mod, "PresMaskPushFn");
        das::addExtern<DAS_BIND_FUN(PresMaskBindFn)>(*this, lib, "pres_mask_bind", mod, "PresMaskBindFn");
        das::addExtern<DAS_BIND_FUN(PresMaskPopFn)>(*this, lib, "pres_mask_pop", mod, "PresMaskPopFn");
        das::addExtern<DAS_BIND_FUN(PresQualityRequestTierFn)>(*this, lib, "pres_quality_request_tier", mod, "PresQualityRequestTierFn");

        das::addExtern<DAS_BIND_FUN(PresCameraFollowFn)>(*this, lib, "pres_camera_follow", mod, "PresCameraFollowFn");
        das::addExtern<DAS_BIND_FUN(PresCameraShakeFn)>(*this, lib, "pres_camera_shake", mod, "PresCameraShakeFn");
        das::addExtern<DAS_BIND_FUN(PresCameraParallaxFn)>(*this, lib, "pres_camera_parallax", mod, "PresCameraParallaxFn");
        das::addExtern<DAS_BIND_FUN(PresTargetCreateFn)>(*this, lib, "pres_target_create", mod, "PresTargetCreateFn");
        das::addExtern<DAS_BIND_FUN(PresTargetRouteFn)>(*this, lib, "pres_target_route", mod, "PresTargetRouteFn");
        das::addExtern<DAS_BIND_FUN(PresTargetReadAsyncFn)>(*this, lib, "pres_target_read_async", mod, "PresTargetReadAsyncFn");
        das::addExtern<DAS_BIND_FUN(PresUiBindImageFn)>(*this, lib, "pres_ui_bind_image", mod, "PresUiBindImageFn");
        das::addExtern<DAS_BIND_FUN(PresUiBindVisualFn)>(*this, lib, "pres_ui_bind_visual", mod, "PresUiBindVisualFn");
        das::addExtern<DAS_BIND_FUN(PresUiUnbindFn)>(*this, lib, "pres_ui_unbind", mod, "PresUiUnbindFn");
        das::addExtern<DAS_BIND_FUN(PresUiBindDeclaredVisualFn)>(*this, lib, "pres_ui_bind_declared_visual", mod,
                                                                 "PresUiBindDeclaredVisualFn");
        das::addExtern<DAS_BIND_FUN(PresUiUnbindDeclaredFn)>(*this, lib, "pres_ui_unbind_declared", mod,
                                                            "PresUiUnbindDeclaredFn");

        das::addExtern<DAS_BIND_FUN(PresEffectDetachFn)>(*this, lib, "pres_effect_detach", mod, "PresEffectDetachFn");
        das::addExtern<DAS_BIND_FUN(PresEffectStopEmissionFn)>(*this, lib, "pres_effect_stop_emission", mod, "PresEffectStopEmissionFn");
        das::addExtern<DAS_BIND_FUN(PresEffectReleaseFn)>(*this, lib, "pres_effect_release", mod, "PresEffectReleaseFn");
        das::addExtern<DAS_BIND_FUN(PresEffectStopEmissionHandleFn)>(*this, lib, "pres_effect_stop_emission_handle",
                                                                     mod, "PresEffectStopEmissionHandleFn");
        das::addExtern<DAS_BIND_FUN(PresEffectReleaseHandleFn)>(*this, lib, "pres_effect_release_handle", mod,
                                                               "PresEffectReleaseHandleFn");
        das::addExtern<DAS_BIND_FUN(PresGeometryStopSamplingFn)>(*this, lib, "pres_geometry_stop_sampling", mod, "PresGeometryStopSamplingFn");
        das::addExtern<DAS_BIND_FUN(PresTargetReleaseFn)>(*this, lib, "pres_target_release", mod, "PresTargetReleaseFn");
        das::addExtern<DAS_BIND_FUN(PresScopeRetireFn)>(*this, lib, "pres_scope_retire", mod, "PresScopeRetireFn");

        // Wave 11: Spatial 2D Queries & Camera2D Feel Controls (1:1 with Wave 10 IScriptWorldContext).
        das::addExtern<DAS_BIND_FUN(WorldQueryCountInRectFn)>(*this, lib, "world_query_count_in_rect", mod, "WorldQueryCountInRectFn");
        das::addExtern<DAS_BIND_FUN(WorldQueryCountInRadiusFn)>(*this, lib, "world_query_count_in_radius", mod, "WorldQueryCountInRadiusFn");
        das::addExtern<DAS_BIND_FUN(WorldQueryCountInRectFilteredFn)>(*this, lib, "world_query_count_in_rect_filtered", mod, "WorldQueryCountInRectFilteredFn");
        das::addExtern<DAS_BIND_FUN(WorldQueryCountInRadiusFilteredFn)>(*this, lib, "world_query_count_in_radius_filtered", mod, "WorldQueryCountInRadiusFilteredFn");
        das::addExtern<DAS_BIND_FUN(WorldFindNearestEntityFn)>(*this, lib, "world_find_nearest_entity", mod, "WorldFindNearestEntityFn");
        das::addExtern<DAS_BIND_FUN(WorldFindNearestEntityUuidFn)>(*this, lib, "world_find_nearest_entity_uuid", mod, "WorldFindNearestEntityUuidFn");
        das::addExtern<DAS_BIND_FUN(WorldFindNearestEntityFilteredFn)>(*this, lib, "world_find_nearest_entity_filtered", mod, "WorldFindNearestEntityFilteredFn");
        das::addExtern<DAS_BIND_FUN(WorldFindNearestEntityFilteredUuidFn)>(*this, lib, "world_find_nearest_entity_filtered_uuid", mod, "WorldFindNearestEntityFilteredUuidFn");
        das::addExtern<DAS_BIND_FUN(WorldNearestEntityHitFn)>(*this, lib, "world_nearest_entity_hit", rd, "WorldNearestEntityHitFn");
        das::addExtern<DAS_BIND_FUN(WorldNearestEntityUuidHiFn)>(*this, lib, "world_nearest_entity_uuid_hi", rd, "WorldNearestEntityUuidHiFn");
        das::addExtern<DAS_BIND_FUN(WorldNearestEntityUuidLoFn)>(*this, lib, "world_nearest_entity_uuid_lo", rd, "WorldNearestEntityUuidLoFn");
        das::addExtern<DAS_BIND_FUN(WorldNearestEntityWorldKeyFn)>(*this, lib, "world_nearest_entity_world_key", rd, "WorldNearestEntityWorldKeyFn");
        das::addExtern<DAS_BIND_FUN(WorldNearestEntityIndexFn)>(*this, lib, "world_nearest_entity_index", rd, "WorldNearestEntityIndexFn");
        das::addExtern<DAS_BIND_FUN(WorldNearestEntityDistSqFn)>(*this, lib, "world_nearest_entity_dist_sq", rd, "WorldNearestEntityDistSqFn");
        das::addExtern<DAS_BIND_FUN(CameraAddTraumaFn)>(*this, lib, "camera_add_trauma", mod, "CameraAddTraumaFn");
        das::addExtern<DAS_BIND_FUN(CameraConfigureShakeFn)>(*this, lib, "camera_configure_shake", mod, "CameraConfigureShakeFn");
        das::addExtern<DAS_BIND_FUN(CameraConfigureFollowDeadzoneFn)>(*this, lib, "camera_configure_follow_deadzone", mod, "CameraConfigureFollowDeadzoneFn");
        das::addExtern<DAS_BIND_FUN(CameraSetWorldBoundsFn)>(*this, lib, "camera_set_world_bounds", mod, "CameraSetWorldBoundsFn");
        das::addExtern<DAS_BIND_FUN(CameraSetPixelSnapFn)>(*this, lib, "camera_set_pixel_snap", mod, "CameraSetPixelSnapFn");
        das::addExtern<DAS_BIND_FUN(CameraResetShakeFn)>(*this, lib, "camera_reset_shake", mod, "CameraResetShakeFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotValidFn)>(*this, lib, "camera_snapshot_valid", rd, "CameraSnapshotValidFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotGenerationFn)>(*this, lib, "camera_snapshot_generation", rd, "CameraSnapshotGenerationFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotFixedXFn)>(*this, lib, "camera_snapshot_fixed_x", rd, "CameraSnapshotFixedXFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotFixedYFn)>(*this, lib, "camera_snapshot_fixed_y", rd, "CameraSnapshotFixedYFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotFixedZoomFn)>(*this, lib, "camera_snapshot_fixed_zoom", rd, "CameraSnapshotFixedZoomFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotFixedRotationFn)>(*this, lib, "camera_snapshot_fixed_rotation", rd, "CameraSnapshotFixedRotationFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotVisualXFn)>(*this, lib, "camera_snapshot_visual_x", rd, "CameraSnapshotVisualXFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotVisualYFn)>(*this, lib, "camera_snapshot_visual_y", rd, "CameraSnapshotVisualYFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotVisualZoomFn)>(*this, lib, "camera_snapshot_visual_zoom", rd, "CameraSnapshotVisualZoomFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotShakeOffsetXFn)>(*this, lib, "camera_snapshot_shake_offset_x", rd, "CameraSnapshotShakeOffsetXFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotShakeOffsetYFn)>(*this, lib, "camera_snapshot_shake_offset_y", rd, "CameraSnapshotShakeOffsetYFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotShakeTraumaFn)>(*this, lib, "camera_snapshot_shake_trauma", rd, "CameraSnapshotShakeTraumaFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotShakeIntensityFn)>(*this, lib, "camera_snapshot_shake_intensity", rd, "CameraSnapshotShakeIntensityFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotFollowEnabledFn)>(*this, lib, "camera_snapshot_follow_enabled", rd, "CameraSnapshotFollowEnabledFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotReducedMotionFn)>(*this, lib, "camera_snapshot_reduced_motion", rd, "CameraSnapshotReducedMotionFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotPixelSnapFn)>(*this, lib, "camera_snapshot_pixel_snap", rd, "CameraSnapshotPixelSnapFn");
        das::addExtern<DAS_BIND_FUN(CameraSnapshotClampToBoundsFn)>(*this, lib, "camera_snapshot_clamp_to_bounds", rd, "CameraSnapshotClampToBoundsFn");

        // Group 7: Read-Only UI Component State Feedback.
        das::addExtern<DAS_BIND_FUN(UiStateThemeIdFn)>(*this, lib, "ui_state_theme_id", rd, "UiStateThemeIdFn");
        das::addExtern<DAS_BIND_FUN(UiStateThemeGenerationFn)>(*this, lib, "ui_state_theme_generation", rd, "UiStateThemeGenerationFn");
        das::addExtern<DAS_BIND_FUN(UiActiveToastCountFn)>(*this, lib, "ui_active_toast_count", rd, "UiActiveToastCountFn");
        das::addExtern<DAS_BIND_FUN(UiStateQueuedToastCountFn)>(*this, lib, "ui_state_queued_toast_count", rd, "UiStateQueuedToastCountFn");
        das::addExtern<DAS_BIND_FUN(UiStateVirtualListCountFn)>(*this, lib, "ui_state_virtual_list_count", rd, "UiStateVirtualListCountFn");
        das::addExtern<DAS_BIND_FUN(UiStateHasPendingThemeSwitchFn)>(*this, lib, "ui_state_has_pending_theme_switch", rd, "UiStateHasPendingThemeSwitchFn");
        das::addExtern<DAS_BIND_FUN(UiStateHasActiveConfirmFn)>(*this, lib, "ui_state_has_active_confirm", rd, "UiStateHasActiveConfirmFn");
        das::addExtern<DAS_BIND_FUN(UiStateActiveConfirmArmedFn)>(*this, lib, "ui_state_active_confirm_armed", rd, "UiStateActiveConfirmArmedFn");
        das::addExtern<DAS_BIND_FUN(UiLastConfirmHasResultFn)>(*this, lib, "ui_last_confirm_has_result", rd, "UiLastConfirmHasResultFn");
        das::addExtern<DAS_BIND_FUN(UiLastConfirmOutcomeFn)>(*this, lib, "ui_last_confirm_outcome", rd, "UiLastConfirmOutcomeFn");
        das::addExtern<DAS_BIND_FUN(UiLastConfirmRequestTagFn)>(*this, lib, "ui_last_confirm_request_tag", rd, "UiLastConfirmRequestTagFn");
        das::addExtern<DAS_BIND_FUN(UiLastConfirmWindowIdFn)>(*this, lib, "ui_last_confirm_window_id", rd, "UiLastConfirmWindowIdFn");
        das::addExtern<DAS_BIND_FUN(UiLastConfirmGuardBlockedFn)>(*this, lib, "ui_last_confirm_guard_blocked", rd, "UiLastConfirmGuardBlockedFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListExistsFn)>(*this, lib, "ui_virtual_list_exists", rd, "UiVirtualListExistsFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListTotalCountFn)>(*this, lib, "ui_virtual_list_total_count", rd, "UiVirtualListTotalCountFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListFirstVisibleFn)>(*this, lib, "ui_virtual_list_first_visible", rd, "UiVirtualListFirstVisibleFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListVisibleCountFn)>(*this, lib, "ui_virtual_list_visible_count", rd, "UiVirtualListVisibleCountFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListSelectedIndexFn)>(*this, lib, "ui_virtual_list_selected_index", rd, "UiVirtualListSelectedIndexFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListSelectedKeyFn)>(*this, lib, "ui_virtual_list_selected_key", rd, "UiVirtualListSelectedKeyFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListScrollOffsetFn)>(*this, lib, "ui_virtual_list_scroll_offset", rd, "UiVirtualListScrollOffsetFn");
        das::addExtern<DAS_BIND_FUN(UiVirtualListMaxScrollOffsetFn)>(*this, lib, "ui_virtual_list_max_scroll_offset", rd, "UiVirtualListMaxScrollOffsetFn");

        // Wave 12: Hitstop, Time-Scale, Haptics & Input Buffer/Combo Queries (1:1 NanoAOT parity).
        das::addExtern<DAS_BIND_FUN(GameplayTriggerHitstopFn)>(*this, lib, "gameplay_trigger_hitstop", mod, "GameplayTriggerHitstopFn");
        das::addExtern<DAS_BIND_FUN(GameplaySetTimeScaleFn)>(*this, lib, "gameplay_set_time_scale", mod, "GameplaySetTimeScaleFn");
        das::addExtern<DAS_BIND_FUN(HapticsPulseFn)>(*this, lib, "haptics_pulse", mod, "HapticsPulseFn");
        das::addExtern<DAS_BIND_FUN(InputConsumeBufferedFn)>(*this, lib, "input_consume_buffered", mod, "InputConsumeBufferedFn");
        das::addExtern<DAS_BIND_FUN(InputHasComboMatchFn)>(*this, lib, "input_has_combo_match", rd, "InputHasComboMatchFn");
        das::addExtern<DAS_BIND_FUN(InputBufferedActionCountFn)>(*this, lib, "input_buffered_action_count", rd, "InputBufferedActionCountFn");
        das::addExtern<DAS_BIND_FUN(InputBufferedActionIdAtFn)>(*this, lib, "input_buffered_action_id_at", rd, "InputBufferedActionIdAtFn");
        das::addExtern<DAS_BIND_FUN(InputActiveComboMatchCountFn)>(*this, lib, "input_active_combo_match_count", rd, "InputActiveComboMatchCountFn");
        das::addExtern<DAS_BIND_FUN(InputActiveComboMatchIdAtFn)>(*this, lib, "input_active_combo_match_id_at", rd, "InputActiveComboMatchIdAtFn");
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
    char sourcePath[128]{};
    uint32_t version = 0u;
    bool hasSchema = false;
    ScriptFieldSchemaDesc schema{};
    ScriptFieldAliasTable aliases{};
    bool hasStagedFields = false;
    ScriptFields stagedFields{};
    uint32_t preservedFieldCount = 0u;
    uint32_t addedFieldCount = 0u;
    uint32_t droppedFieldCount = 0u;
#if NOVA_DASCRIPT_DEV_INSPECT
    uint64_t prepareDurationNs = 0u;
#endif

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
                                                bool hasCurrentSchema,
                                                const ScriptFieldSchemaDesc& currentSchema,
                                                const ScriptFieldSchemaDesc& targetSchema,
                                                const ScriptFieldAliasTable* currentAliases,
                                                const ScriptFieldAliasTable* candidateAliases,
                                                ScriptFields& outFields,
                                                uint32_t& outPreserved,
                                                uint32_t& outAdded,
                                                uint32_t& outDropped,
                                                uint64_t& outBadFieldId,
                                                char* diag, size_t diagCap) noexcept {
    outPreserved = 0u;
    outAdded = 0u;
    outDropped = 0u;
    outBadFieldId = 0u;
    ScriptFields staged{};
    const uint32_t curCount = currentFields.count <= kMaxScriptFields ? currentFields.count : kMaxScriptFields;
    // Preserve values for fields that remain in the target schema.
    for (uint32_t i = 0u; i < curCount; ++i) {
        const ScriptFieldKV& kv = currentFields.entries[i];
        if (IsSchemaTombstone(targetSchema, kv.fieldId)) {
            ++outDropped;
            continue;
        }
        if (const ScriptFieldDesc* target = FindSchemaField(targetSchema, kv.fieldId)) {
            if ((target->flags & ScriptFieldWritable) == 0u) {
                outBadFieldId = kv.fieldId;
                CopyBoundedUtf8(diag, diagCap, "cannot retain script state in a read-only field");
                return Result<void>::Failure(
                    MakeScriptError(ErrorCode::IncompatibleContent, "script field became read-only", i));
            }
            if (staged.count >= kMaxScriptFields) {
                outBadFieldId = kv.fieldId;
                CopyBoundedUtf8(diag, diagCap, "script field capacity exceeded during migration");
                return Result<void>::Failure(
                    MakeScriptError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
            }
            staged.entries[staged.count++] = kv;
            ++outPreserved;
        } else {
            ++outDropped;
        }
    }
    // Initialize newly added fields from declared defaults without truncating,
    // and migrate retired/tombstoned fields when a unique rename alias matches.
    // Preserve implicit defaults of previously declared untouched fields if the
    // new schema changes their defaultValue.
    uint64_t migratedOldIds[kMaxScriptFields]{};
    uint32_t migratedOldCount = 0u;
    for (uint32_t i = 0u; i < targetSchema.fieldCount; ++i) {
        const ScriptFieldDesc& desc = targetSchema.fields[i];
        // Read-only defaults are resolved by GetField. They must never enter
        // the mutable snapshot or a subsequent rollback would reject it.
        if ((desc.flags & ScriptFieldWritable) == 0u) {
            continue;
        }
        bool exists = false;
        for (uint32_t j = 0u; j < staged.count; ++j) {
            if (staged.entries[j].fieldId == desc.stableFieldId) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            const ScriptFieldDesc* oldDesc = hasCurrentSchema ? FindSchemaField(currentSchema, desc.stableFieldId) : nullptr;
            if (oldDesc != nullptr) {
                if (oldDesc->defaultValue != desc.defaultValue) {
                    if (staged.count >= kMaxScriptFields) {
                        outBadFieldId = desc.stableFieldId;
                        CopyBoundedUtf8(diag, diagCap, "script field capacity exceeded during migration");
                        return Result<void>::Failure(
                            MakeScriptError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
                    }
                    staged.entries[staged.count++] = ScriptFieldKV{desc.stableFieldId, oldDesc->defaultValue};
                }
                ++outPreserved;
                continue;
            }

            // Check C19 rename-alias migration from a retired/tombstoned V1 field.
            if (hasCurrentSchema && currentAliases != nullptr && candidateAliases != nullptr) {
                const ScriptFieldAliasEntry* candAlias = FindAliasEntry(*candidateAliases, desc.stableFieldId);
                if (candAlias != nullptr && candAlias->aliasCount > 0u) {
                    const ScriptFieldAliasEntry* matchedOld = nullptr;
                    const uint32_t oldAliasCount =
                        currentAliases->count <= kMaxScriptFields ? currentAliases->count : kMaxScriptFields;
                    for (uint32_t oi = 0u; oi < oldAliasCount; ++oi) {
                        const ScriptFieldAliasEntry& oldEntry = currentAliases->entries[oi];
                        if (!AliasEntriesShareAliasTarget(oldEntry, *candAlias)) {
                            continue;
                        }
                        if (FindSchemaField(targetSchema, oldEntry.stableFieldId) != nullptr) {
                            outBadFieldId = desc.stableFieldId;
                            CopyBoundedUtf8(diag, diagCap,
                                            "script field alias collides with still-active field in target schema");
                            return Result<void>::Failure(
                                MakeScriptError(ErrorCode::AlreadyExists, "colliding active alias target", 84u));
                        }
                        if (matchedOld != nullptr) {
                            outBadFieldId = desc.stableFieldId;
                            CopyBoundedUtf8(diag, diagCap, "ambiguous colliding alias migration source");
                            return Result<void>::Failure(
                                MakeScriptError(ErrorCode::AlreadyExists, "ambiguous alias migration source", 85u));
                        }
                        matchedOld = &oldEntry;
                    }
                    if (matchedOld != nullptr) {
                        for (uint32_t m = 0u; m < migratedOldCount; ++m) {
                            if (migratedOldIds[m] == matchedOld->stableFieldId) {
                                outBadFieldId = desc.stableFieldId;
                                CopyBoundedUtf8(diag, diagCap, "multiple target fields claim the same alias source");
                                return Result<void>::Failure(
                                    MakeScriptError(ErrorCode::AlreadyExists, "duplicate alias migration claim", 86u));
                            }
                        }
                        const ScriptFieldDesc* retiredDesc = FindSchemaField(currentSchema, matchedOld->stableFieldId);
                        if (retiredDesc != nullptr) {
                            if (retiredDesc->exactTypeGuid != desc.exactTypeGuid) {
                                outBadFieldId = desc.stableFieldId;
                                CopyBoundedUtf8(diag, diagCap, "aliased field changed exactTypeGuid");
                                return Result<void>::Failure(
                                    MakeScriptError(ErrorCode::IncompatibleContent, "aliased field type changed", 87u));
                            }
                            const uint32_t kContractFlags =
                                ScriptFieldReadable | ScriptFieldWritable | ScriptFieldExport | ScriptFieldSave |
                                ScriptFieldObserve;
                            if ((retiredDesc->flags & kContractFlags & desc.flags) !=
                                (retiredDesc->flags & kContractFlags)) {
                                outBadFieldId = desc.stableFieldId;
                                CopyBoundedUtf8(diag, diagCap, "aliased field downgraded contract permission flags");
                                return Result<void>::Failure(
                                    MakeScriptError(ErrorCode::IncompatibleContent,
                                                    "aliased field permission downgraded", 88u));
                            }
                            bool hadLiveValue = false;
                            int64_t migratedVal = retiredDesc->defaultValue;
                            for (uint32_t k = 0u; k < curCount; ++k) {
                                if (currentFields.entries[k].fieldId == matchedOld->stableFieldId) {
                                    migratedVal = currentFields.entries[k].value;
                                    hadLiveValue = true;
                                    break;
                                }
                            }
                            if (staged.count >= kMaxScriptFields) {
                                outBadFieldId = desc.stableFieldId;
                                CopyBoundedUtf8(diag, diagCap, "script field capacity exceeded during migration");
                                return Result<void>::Failure(
                                    MakeScriptError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
                            }
                            staged.entries[staged.count++] = ScriptFieldKV{desc.stableFieldId, migratedVal};
                            if (migratedOldCount < kMaxScriptFields) {
                                migratedOldIds[migratedOldCount++] = matchedOld->stableFieldId;
                            }
                            if (hadLiveValue && outDropped > 0u) {
                                --outDropped;
                            }
                            ++outPreserved;
                            continue;
                        }
                    }
                }
            }

            if (staged.count >= kMaxScriptFields) {
                outBadFieldId = desc.stableFieldId;
                CopyBoundedUtf8(diag, diagCap, "script field capacity exceeded during migration");
                return Result<void>::Failure(
                    MakeScriptError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
            }
            staged.entries[staged.count++] = ScriptFieldKV{desc.stableFieldId, desc.defaultValue};
            ++outAdded;
        }
    }
    outFields = staged;
    return Result<void>::Success();
}

#if NOVA_DASCRIPT_DEV_INSPECT
[[nodiscard]] uint64_t DefaultHostMonotonicNs() noexcept {
#if defined(CLOCK_MONOTONIC)
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    }
#else
    struct timespec ts{};
    if (timespec_get(&ts, TIME_UTC) == TIME_UTC) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    }
#endif
    return 0u;
}
#endif

} // namespace

struct DasScriptHostImpl {
    AllocatorContext allocator{};
    // Constructed before active/prepared candidates so shutdown always runs after candidate destruction.
    nova::dascript::DasRuntimeLease lease;
    DasProgramCandidate* active = nullptr;
    DasProgramCandidate* prepared = nullptr;
    uint64_t programGeneration = 0u;
    uint32_t bindingFailures = 0u;
    ScriptFields fields{};
    bool hasSchema = false;
    ScriptFieldSchemaDesc schema{};
    ScriptFieldAliasTable activeAliases{};
    char lastDiag[256]{};
    nova::dascript::StructuredScriptDiagnostic lastStructuredDiag{};

#if NOVA_DASCRIPT_DEV_INSPECT
    struct DevInspectState {
        uint64_t lastReloadDurationNs = 0u;
        uint64_t lastReloadGeneration = 0u;
        uint32_t reloadSuccessCount = 0u;
        uint32_t reloadFailureCount = 0u;
        uint32_t lastPreservedFieldCount = 0u;
        uint32_t lastAddedFieldCount = 0u;
        uint32_t lastDroppedFieldCount = 0u;

        uint64_t stepCount = 0u;
        uint64_t lastStepDurationNs = 0u;
        uint64_t maxStepDurationNs = 0u;
        uint64_t totalStepDurationNs = 0u;

        nova::dascript::StructuredScriptDiagnostic errorHistory[nova::dascript::kMaxDevErrorHistory]{};
        uint32_t errorHistoryHead = 0u;
        uint32_t errorHistoryCount = 0u;
        uint32_t totalErrorCount = 0u;

        nova::dascript::DevWatchCallback watchCallback = nullptr;
        void* watchUserData = nullptr;
        nova::dascript::DevMonotonicClockFn clockFn = nullptr;
        void* clockUserData = nullptr;
    };
    DevInspectState dev{};
#endif

    explicit DasScriptHostImpl(AllocatorContext alloc) noexcept : allocator(alloc) {}
    ~DasScriptHostImpl() {
        delete prepared;
        prepared = nullptr;
        delete active;
        active = nullptr;
    }

#if NOVA_DASCRIPT_DEV_INSPECT
    [[nodiscard]] uint64_t SampleDevClockNs() const noexcept {
        if (dev.clockFn != nullptr) {
            return dev.clockFn(dev.clockUserData);
        }
        return DefaultHostMonotonicNs();
    }

    void PushDevError(const nova::dascript::StructuredScriptDiagnostic& diag) noexcept {
        dev.errorHistory[dev.errorHistoryHead] = diag;
        dev.errorHistoryHead = (dev.errorHistoryHead + 1u) % nova::dascript::kMaxDevErrorHistory;
        if (dev.errorHistoryCount < nova::dascript::kMaxDevErrorHistory) {
            ++dev.errorHistoryCount;
        }
        ++dev.totalErrorCount;
    }

    void EmitDevWatch(nova::dascript::DevWatchEventKind kind, uint64_t gen, uint64_t durationNs,
                      uint32_t preserved = 0u, uint32_t added = 0u, uint32_t dropped = 0u) const noexcept {
        if (dev.watchCallback == nullptr) {
            return;
        }
        nova::dascript::DevWatchEvent ev{};
        ev.kind = kind;
        ev.generation = gen;
        ev.durationNs = durationNs;
        ev.preservedFields = preserved;
        ev.addedFields = added;
        ev.droppedFields = dropped;
        ev.diagnostic = lastStructuredDiag;
        dev.watchCallback(dev.watchUserData, ev);
    }

    void RecordStepTiming(uint64_t elapsedNs, bool failed, bool runtimeException) noexcept {
        ++dev.stepCount;
        dev.lastStepDurationNs = elapsedNs;
        if (elapsedNs > dev.maxStepDurationNs) {
            dev.maxStepDurationNs = elapsedNs;
        }
        dev.totalStepDurationNs += elapsedNs;
        EmitDevWatch(failed ? (runtimeException ? nova::dascript::DevWatchEventKind::RuntimeError
                                                : nova::dascript::DevWatchEventKind::StepFailed)
                            : nova::dascript::DevWatchEventKind::StepCompleted,
                     programGeneration, elapsedNs);
    }
#endif

    void RecordStructuredFailure(ErrorCode code, nova::dascript::DiagnosticCategory category,
                                 const char* sourceFile, uint32_t line, uint32_t column,
                                 const char* message, uint64_t fieldId = 0u,
                                 uint64_t attemptedGen = 0u) noexcept {
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.line = line;
        s.column = column;
        s.fieldId = fieldId;
        s.lastKnownGoodGeneration = active != nullptr ? programGeneration : 0u;
        s.attemptedGeneration = attemptedGen != 0u ? attemptedGen : s.lastKnownGoodGeneration;
        const char* fileToCopy = (sourceFile != nullptr && sourceFile[0] != '\0')
                                     ? sourceFile
                                     : (active != nullptr ? active->sourcePath : "");
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), fileToCopy);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), message);
        lastStructuredDiag = s;
#if NOVA_DASCRIPT_DEV_INSPECT
        PushDevError(s);
#endif
    }

    void ClearStructuredSuccess() noexcept {
        lastStructuredDiag = nova::dascript::StructuredScriptDiagnostic{};
        lastStructuredDiag.lastKnownGoodGeneration = active != nullptr ? programGeneration : 0u;
        lastStructuredDiag.attemptedGeneration = lastStructuredDiag.lastKnownGoodGeneration;
        if (active != nullptr) {
            nova::dascript::detail::CopyUtf8Bounded(lastStructuredDiag.sourceFile,
                                                    sizeof(lastStructuredDiag.sourceFile), active->sourcePath);
        }
    }

    void FormatRuntimeExceptionDiag(const char* sourceFile, uint32_t line, uint32_t column,
                                    const char* excMsg) noexcept {
        if (sourceFile != nullptr && sourceFile[0] != '\0' && line != 0u) {
            const int n = snprintf(lastDiag, sizeof(lastDiag), "%s:%u:%u: ", sourceFile,
                                   static_cast<unsigned int>(line), static_cast<unsigned int>(column));
            const size_t offset = n > 0 && static_cast<size_t>(n) < sizeof(lastDiag) ? static_cast<size_t>(n) : 0u;
            CopyBoundedUtf8(lastDiag + offset, sizeof(lastDiag) - offset, excMsg);
        } else {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), excMsg);
        }
    }

    Result<void> AcquireLease() noexcept {
        try {
            lease.Acquire(&InitRuntime2DDasCore, &RegisterRuntime2DModule, &FinalizeRuntime2DInit, &ShutdownRuntime2DDas);
            return Result<void>::Success();
        } catch (...) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "daScript runtime lease initialization failed");
            RecordStructuredFailure(ErrorCode::InternalError, nova::dascript::DiagnosticCategory::Internal,
                                    "", 0u, 0u, lastDiag);
            return Result<void>::Failure(
                MakeScriptError(ErrorCode::InternalError, "daScript runtime lease init failed", 1u));
        }
    }

    Result<void> FieldCapacityFailure() noexcept {
        constexpr const char* message = "script field capacity exceeded";
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), message);
        RecordStructuredFailure(ErrorCode::OutOfCapacity, nova::dascript::DiagnosticCategory::Capacity,
                                active != nullptr ? active->sourcePath : "", 0u, 0u, message);
        return Result<void>::Failure(MakeScriptError(ErrorCode::OutOfCapacity, message, 17u));
    }

    Result<void> FieldSchemaFailure(uint64_t fieldId) noexcept {
        char msg[160]{};
        snprintf(msg, sizeof(msg), "script field schema violation field=%llu",
                 static_cast<unsigned long long>(fieldId));
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), msg);
        RecordStructuredFailure(ErrorCode::IncompatibleContent, nova::dascript::DiagnosticCategory::RuntimeContract,
                                active != nullptr ? active->sourcePath : "", 0u, 0u, msg, fieldId);
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::IncompatibleContent, "script field schema violation", 18u));
    }

    Result<DasProgramCandidate*> BuildCandidate(StringView moduleName, StringView dasSource, bool isReload,
                                                const ScriptFieldSchemaDesc* candidateSchema) noexcept {
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tStartNs = SampleDevClockNs();
#endif
        const uint64_t attemptedGen = isReload ? (programGeneration + 1u) : (programGeneration + 1u);
        auto emitRejected = [&]() noexcept {
#if NOVA_DASCRIPT_DEV_INSPECT
            if (isReload) {
                const uint64_t tEndNs = SampleDevClockNs();
                ++dev.reloadFailureCount;
                EmitDevWatch(nova::dascript::DevWatchEventKind::ReloadRejected, attemptedGen,
                             tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u);
            }
#endif
        };

        if (moduleName.IsEmpty() || dasSource.IsEmpty() || moduleName.Size() >= kMaxModuleNameBytes ||
            dasSource.Size() > kMaxScriptSourceBytes ||
            memchr(moduleName.Data(), 0, moduleName.Size()) != nullptr ||
            memchr(dasSource.Data(), 0, dasSource.Size()) != nullptr) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "empty or invalid moduleName or dasSource");
            RecordStructuredFailure(ErrorCode::InvalidArgument, nova::dascript::DiagnosticCategory::InputValidation,
                                    "", 0u, 0u, lastDiag, 0u, attemptedGen);
            emitRejected();
            return Result<DasProgramCandidate*>::Failure(
                MakeScriptError(ErrorCode::InvalidArgument, "invalid script source", 1u));
        }

        char vpath[128]{};
        snprintf(vpath, sizeof(vpath), "res://%.*s", static_cast<int>(moduleName.Size()), moduleName.Data());

        const uint32_t activeVersion = active != nullptr ? active->version : 0u;
        if (isReload && activeVersion == UINT32_MAX) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "script version exhausted");
            RecordStructuredFailure(ErrorCode::Overflow, nova::dascript::DiagnosticCategory::Capacity,
                                    vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
            emitRejected();
            return Result<DasProgramCandidate*>::Failure(
                MakeScriptError(ErrorCode::Overflow, "script version exhausted", 19u));
        }

        ScriptFieldAliasTable candidateAliases{};
        {
            uint64_t badAliasField = 0u;
            Result<void> parsedAliases =
                ParseScriptFieldAliasDirectives(dasSource, candidateAliases, lastDiag, sizeof(lastDiag), &badAliasField);
            if (parsedAliases.IsErr()) {
                ++bindingFailures;
                RecordStructuredFailure(parsedAliases.Code(), nova::dascript::DiagnosticCategory::Schema,
                                        vpath, 0u, 0u, lastDiag, badAliasField, attemptedGen);
                emitRejected();
                return Result<DasProgramCandidate*>::Failure(parsedAliases.GetError());
            }
            const ScriptFieldSchemaDesc* validateAgainst =
                candidateSchema != nullptr ? candidateSchema : (hasSchema ? &schema : nullptr);
            if (validateAgainst != nullptr && candidateAliases.count > 0u) {
                Result<void> schemaAliasValid = ValidateScriptAliasTable(
                    candidateAliases, validateAgainst, lastDiag, sizeof(lastDiag), &badAliasField);
                if (schemaAliasValid.IsErr()) {
                    ++bindingFailures;
                    RecordStructuredFailure(schemaAliasValid.Code(), nova::dascript::DiagnosticCategory::Schema,
                                            vpath, 0u, 0u, lastDiag, badAliasField, attemptedGen);
                    emitRejected();
                    return Result<DasProgramCandidate*>::Failure(schemaAliasValid.GetError());
                }
            }
            if (isReload && activeAliases.count > 0u && candidateAliases.count > 0u) {
                Result<void> aliasTransition =
                    CheckAliasTransition(activeAliases, candidateAliases, lastDiag, sizeof(lastDiag), &badAliasField);
                if (aliasTransition.IsErr()) {
                    ++bindingFailures;
                    RecordStructuredFailure(aliasTransition.Code(), nova::dascript::DiagnosticCategory::Migration,
                                            vpath, 0u, 0u, lastDiag, badAliasField, attemptedGen);
                    emitRejected();
                    return Result<DasProgramCandidate*>::Failure(aliasTransition.GetError());
                }
            }
        }

        ScriptFields stagedFields{};
        bool hasStagedFields = false;
        uint32_t stagedPreserved = 0u;
        uint32_t stagedAdded = 0u;
        uint32_t stagedDropped = 0u;
        if (candidateSchema != nullptr) {
            uint64_t badFieldId = 0u;
            Result<void> schemaCheck =
                (isReload && hasSchema)
                    ? CheckSchemaTransition(schema, *candidateSchema, lastDiag, sizeof(lastDiag), &badFieldId)
                    : ValidateSchemaDesc(*candidateSchema, lastDiag, sizeof(lastDiag), &badFieldId);
            if (schemaCheck.IsErr()) {
                ++bindingFailures;
                RecordStructuredFailure(schemaCheck.Code(),
                                        (isReload && hasSchema) ? nova::dascript::DiagnosticCategory::Migration
                                                                : nova::dascript::DiagnosticCategory::Schema,
                                        vpath, 0u, 0u, lastDiag, badFieldId, attemptedGen);
                emitRejected();
                return Result<DasProgramCandidate*>::Failure(schemaCheck.GetError());
            }
            if (isReload) {
                Result<void> stageRes = StageFieldsForSchema(
                    fields, hasSchema, schema, *candidateSchema,
                    activeAliases.count > 0u ? &activeAliases : nullptr,
                    candidateAliases.count > 0u ? &candidateAliases : nullptr,
                    stagedFields, stagedPreserved, stagedAdded, stagedDropped,
                    badFieldId, lastDiag, sizeof(lastDiag));
                if (stageRes.IsErr()) {
                    ++bindingFailures;
                    RecordStructuredFailure(stageRes.Code(), nova::dascript::DiagnosticCategory::Migration,
                                            vpath, 0u, 0u, lastDiag, badFieldId, attemptedGen);
                    emitRejected();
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
                RecordStructuredFailure(ErrorCode::OutOfMemory, nova::dascript::DiagnosticCategory::Capacity,
                                        vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
                emitRejected();
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::OutOfMemory, "candidate host OOM", 2u));
            }
            if (!candidate->sourceCopy.TryAssignCString(dasSource)) {
                delete candidate;
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "source copy OOM");
                RecordStructuredFailure(ErrorCode::OutOfMemory, nova::dascript::DiagnosticCategory::Capacity,
                                        vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
                emitRejected();
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::OutOfMemory, "source copy OOM", 2u));
            }
            CopyBoundedUtf8(candidate->sourcePath, sizeof(candidate->sourcePath), vpath);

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
                ++bindingFailures;
                if (candidate->program && !candidate->program->errors.empty()) {
                    // The compiler log may be empty. The first structured error is
                    // owned by the candidate, so copy it before discarding the program.
                    const auto& error = candidate->program->errors[0];
                    const int n = snprintf(lastDiag, sizeof(lastDiag), "%s:%u:%u: ", vpath,
                                           static_cast<unsigned int>(error.at.line),
                                           static_cast<unsigned int>(error.at.column));
                    const size_t offset = n > 0 && static_cast<size_t>(n) < sizeof(lastDiag)
                                              ? static_cast<size_t>(n) : 0u;
                    CopyBoundedUtf8(lastDiag + offset, sizeof(lastDiag) - offset, error.what.c_str());
                    RecordStructuredFailure(ErrorCode::InvalidArgument,
                                            nova::dascript::detail::ClassifyCompileMessage(error.what.c_str()),
                                            vpath, error.at.line, error.at.column, error.what.c_str(),
                                            0u, attemptedGen);
                } else {
                    const auto logStr = log.str();
                    const char* msg = logStr.empty() ? "daScript compile failed" : logStr.c_str();
                    CopyBoundedUtf8(lastDiag, sizeof(lastDiag), msg);
                    RecordStructuredFailure(ErrorCode::InvalidArgument,
                                            nova::dascript::DiagnosticCategory::Compile,
                                            vpath, 0u, 0u, msg, 0u, attemptedGen);
                }
                delete candidate;
                emitRejected();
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
                    RecordStructuredFailure(ErrorCode::CompileFailed, nova::dascript::DiagnosticCategory::Policy,
                                            vpath, 0u, 0u, msg, 0u, attemptedGen);
                    emitRejected();
                    return Result<DasProgramCandidate*>::Failure(
                        MakeScriptError(ErrorCode::CompileFailed, "unapproved script option", 8u));
                }
            }

            candidate->context = new (std::nothrow) das::Context(candidate->program->getContextStackSize());
            if (candidate->context == nullptr) {
                delete candidate;
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "daScript context OOM");
                RecordStructuredFailure(ErrorCode::OutOfMemory, nova::dascript::DiagnosticCategory::Capacity,
                                        vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
                emitRejected();
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::OutOfMemory, "daScript context OOM", 4u));
            }
            if (!candidate->program->simulate(*candidate->context, log)) {
                uint32_t errLine = 0u;
                uint32_t errCol = 0u;
                const auto logStr = log.str();
                const char* simMsg = logStr.empty() ? "daScript simulate failed" : logStr.c_str();
                if (!candidate->program->errors.empty()) {
                    const auto& err = candidate->program->errors[0];
                    errLine = err.at.line;
                    errCol = err.at.column;
                    simMsg = err.what.c_str();
                }
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag), simMsg);
                RecordStructuredFailure(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::LinkSimulate,
                                        vpath, errLine, errCol, simMsg, 0u, attemptedGen);
                delete candidate;
                ++bindingFailures;
                emitRejected();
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
                RecordStructuredFailure(ErrorCode::IncompatibleContent, nova::dascript::DiagnosticCategory::Binding,
                                        vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
                emitRejected();
                return Result<DasProgramCandidate*>::Failure(
                    MakeScriptError(ErrorCode::IncompatibleContent, "invalid on_step signature", 6u));
            }
            if (isReload && active != nullptr && isWorldMode != active->isWorldContext) {
                delete candidate;
                ++bindingFailures;
                CopyBoundedUtf8(lastDiag, sizeof(lastDiag),
                                "hot-reload cannot switch between Runtime2DStepCtx and Runtime2DWorldCtx");
                RecordStructuredFailure(ErrorCode::IncompatibleContent, nova::dascript::DiagnosticCategory::Binding,
                                        vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
                emitRejected();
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
                    RecordStructuredFailure(ErrorCode::IncompatibleContent, nova::dascript::DiagnosticCategory::Binding,
                                            vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
                    emitRejected();
                    return Result<DasProgramCandidate*>::Failure(
                        MakeScriptError(ErrorCode::IncompatibleContent, "invalid on_reset signature", 9u));
                }
            }

            candidate->fnStep = stepFn;
            candidate->fnReset = resetFn;
            candidate->isWorldContext = isWorldMode;
            candidate->version = isReload ? (activeVersion + 1u) : 1u;
            candidate->aliases = candidateAliases;
            if (candidateSchema != nullptr) {
                candidate->hasSchema = true;
                candidate->schema = *candidateSchema;
                candidate->hasStagedFields = hasStagedFields;
                candidate->stagedFields = stagedFields;
                candidate->preservedFieldCount = stagedPreserved;
                candidate->addedFieldCount = stagedAdded;
                candidate->droppedFieldCount = stagedDropped;
            } else if (isReload) {
                candidate->preservedFieldCount = fields.count <= kMaxScriptFields ? fields.count : kMaxScriptFields;
            }
#if NOVA_DASCRIPT_DEV_INSPECT
            {
                const uint64_t tEndNs = SampleDevClockNs();
                candidate->prepareDurationNs = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
            }
#endif
            return Result<DasProgramCandidate*>::Success(candidate);
        } catch (...) {
            delete candidate;
            ++bindingFailures;
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "daScript exception caught at bridge boundary");
            RecordStructuredFailure(ErrorCode::InternalError, nova::dascript::DiagnosticCategory::Internal,
                                    vpath, 0u, 0u, lastDiag, 0u, attemptedGen);
            emitRejected();
            return Result<DasProgramCandidate*>::Failure(
                MakeScriptError(ErrorCode::InternalError, "daScript bridge exception", 7u));
        }
    }

    // A schema migration captures the old fields during prepare. Do not
    // acknowledge later writes that the allocation-free swap would discard.
    [[nodiscard]] bool FieldsFrozen() const noexcept {
        return prepared != nullptr && prepared->hasStagedFields;
    }

    [[nodiscard]] Result<void> PendingReloadFailure() noexcept {
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "commit or cancel the prepared reload first");
        RecordStructuredFailure(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::RuntimeContract,
                                active != nullptr ? active->sourcePath : "", 0u, 0u, lastDiag);
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "prepared reload pending", 35u));
    }

    Result<void> CommitPrepared() noexcept {
        if (prepared == nullptr) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "no prepared reload candidate");
            RecordStructuredFailure(ErrorCode::NotFound, nova::dascript::DiagnosticCategory::RuntimeContract,
                                    active != nullptr ? active->sourcePath : "", 0u, 0u, lastDiag);
            return Result<void>::Failure(MakeScriptError(ErrorCode::NotFound, "no prepared reload candidate", 34u));
        }
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tCommitStartNs = SampleDevClockNs();
#endif
        // No-allocation, no-fail atomic swap of active candidate and staged state.
        DasProgramCandidate* oldActive = active;
        active = prepared;
        prepared = nullptr;
        ++programGeneration;
        if (active->hasSchema) {
            schema = active->schema;
            hasSchema = true;
        }
        activeAliases = active->aliases;
        if (active->hasStagedFields) {
            fields = active->stagedFields;
        }
        const uint32_t preserved = active->preservedFieldCount;
        const uint32_t added = active->addedFieldCount;
        const uint32_t dropped = active->droppedFieldCount;
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t prepNs = active->prepareDurationNs;
#endif
        delete oldActive;
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
        ClearStructuredSuccess();
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tCommitEndNs = SampleDevClockNs();
        const uint64_t commitNs = tCommitEndNs >= tCommitStartNs ? (tCommitEndNs - tCommitStartNs) : 0u;
        dev.lastReloadDurationNs = prepNs + commitNs;
        dev.lastReloadGeneration = programGeneration;
        ++dev.reloadSuccessCount;
        dev.lastPreservedFieldCount = preserved;
        dev.lastAddedFieldCount = added;
        dev.lastDroppedFieldCount = dropped;
        EmitDevWatch(nova::dascript::DevWatchEventKind::ReloadCommitted, programGeneration,
                     dev.lastReloadDurationNs, preserved, added, dropped);
#else
        (void)preserved;
        (void)added;
        (void)dropped;
#endif
        return Result<void>::Success();
    }

    Result<void> InvokeWorldEntry(das::SimFunction* fn, IScriptWorldContext& world, const char* opLabel) noexcept {
        if (active == nullptr || active->context == nullptr || !active->isWorldContext) {
            return Result<void>::Failure(
                MakeScriptError(ErrorCode::InvalidState, "no active Runtime2DWorldCtx program", 40u));
        }
        if (FieldsFrozen()) {
            return PendingReloadFailure();
        }
        const StringView worldDigest = world.PresentationProtocolDigest();
        if (!worldDigest.IsEmpty() && worldDigest != StringView(kScriptPresentationProtocolDigestSha256)) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "presentation protocol digest mismatch");
            RecordStructuredFailure(ErrorCode::IncompatibleContent, nova::dascript::DiagnosticCategory::RuntimeContract,
                                    active->sourcePath, 0u, 0u, lastDiag);
            const Error err = MakeScriptError(ErrorCode::IncompatibleContent, "presentation protocol digest mismatch", 40u);
            world.LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        if (fn == nullptr) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
            ClearStructuredSuccess();
            return Result<void>::Success();
        }
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tStartNs = SampleDevClockNs();
#endif
        ScriptWorldBridgeCtx bridgeCtx{};
        bridgeCtx.world = &world;
        bridgeCtx.stepInfo = world.StepInfo();
        bridgeCtx.programGeneration = programGeneration;
        bridgeCtx.batch.Reset();
        bridgeCtx.nearestEntity.Reset();
        InvocationCleanup cleanup{*active};

        try {
            active->context->clearException();
            vec4f arg = das::cast<ScriptWorldBridgeCtx*>::from(&bridgeCtx);
            active->context->evalWithCatch(fn, &arg);
            if (const char* exc = active->context->getException()) {
                const uint32_t line = active->context->exceptionAt.line;
                const uint32_t col = active->context->exceptionAt.column;
                const char* excMsg = exc[0] != '\0' ? exc : opLabel;
                FormatRuntimeExceptionDiag(active->sourcePath, line, col, excMsg);
                RecordStructuredFailure(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::RuntimeException,
                                        active->sourcePath, line, col, excMsg);
#if NOVA_DASCRIPT_DEV_INSPECT
                const uint64_t tEndNs = SampleDevClockNs();
                RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, true);
#endif
                const Error err = MakeScriptError(ErrorCode::InvalidState, opLabel, 41u);
                world.LatchScriptFault(err);
                return Result<void>::Failure(err);
            }
        } catch (...) {
            CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "C++ exception during daScript world invocation");
            RecordStructuredFailure(ErrorCode::InternalError, nova::dascript::DiagnosticCategory::Internal,
                                    active->sourcePath, 0u, 0u, lastDiag);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = SampleDevClockNs();
            RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, true);
#endif
            const Error err = MakeScriptError(ErrorCode::InternalError, "daScript world exception", 42u);
            world.LatchScriptFault(err);
            return Result<void>::Failure(err);
        }

        if (bridgeCtx.batch.errorLatch.HasError()) {
            const auto fe = bridgeCtx.batch.errorLatch.First();
            const Error err = MakeScriptError(ContractErrorToErrorCode(fe.code), "script batch error latched", fe.opIndex);
            CopyBoundedView(lastDiag, sizeof(lastDiag), err.message);
            RecordStructuredFailure(err.code, nova::dascript::DiagnosticCategory::RuntimeContract,
                                    active->sourcePath, 0u, 0u, lastDiag, fe.fieldId);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = SampleDevClockNs();
            RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, false);
#endif
            if (!world.ErrorLatch().hasError) {
                world.LatchFirstError(fe);
            }
            return Result<void>::Failure(err);
        }
        const ScriptErrorLatch latch = world.ErrorLatch();
        if (latch.hasError) {
            CopyBoundedView(lastDiag, sizeof(lastDiag), latch.firstError.message);
            RecordStructuredFailure(latch.firstError.code, nova::dascript::DiagnosticCategory::RuntimeContract,
                                    active->sourcePath, 0u, 0u, lastDiag);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = SampleDevClockNs();
            RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, false);
#endif
            return Result<void>::Failure(latch.firstError);
        }
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
        ClearStructuredSuccess();
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tEndNs = SampleDevClockNs();
        RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, false, false);
#endif
        return Result<void>::Success();
    }
};

namespace {

constexpr uint32_t kMaxRegisteredDasHosts = 64u;

struct HostRegistryEntry {
    const DasScriptHost2D* host = nullptr;
    DasScriptHostImpl* impl = nullptr;
};

struct HostRegistry {
    HostRegistryEntry entries[kMaxRegisteredDasHosts]{};
    std::atomic<uint32_t> spinLock{0u};
};

HostRegistry& SharedHostRegistry() noexcept {
    static HostRegistry s_registry{};
    return s_registry;
}

void LockRegistry(HostRegistry& reg) noexcept {
    while (reg.spinLock.exchange(1u, std::memory_order_acquire) != 0u) {
    }
}

void UnlockRegistry(HostRegistry& reg) noexcept {
    reg.spinLock.store(0u, std::memory_order_release);
}

void RegisterHostImpl(const DasScriptHost2D* host, DasScriptHostImpl* impl) noexcept {
    if (host == nullptr || impl == nullptr) {
        return;
    }
    HostRegistry& reg = SharedHostRegistry();
    LockRegistry(reg);
    for (uint32_t i = 0u; i < kMaxRegisteredDasHosts; ++i) {
        if (reg.entries[i].host == host) {
            reg.entries[i].impl = impl;
            UnlockRegistry(reg);
            return;
        }
    }
    for (uint32_t i = 0u; i < kMaxRegisteredDasHosts; ++i) {
        if (reg.entries[i].host == nullptr) {
            reg.entries[i].host = host;
            reg.entries[i].impl = impl;
            UnlockRegistry(reg);
            return;
        }
    }
    UnlockRegistry(reg);
}

void UnregisterHostImpl(const DasScriptHost2D* host) noexcept {
    if (host == nullptr) {
        return;
    }
    HostRegistry& reg = SharedHostRegistry();
    LockRegistry(reg);
    for (uint32_t i = 0u; i < kMaxRegisteredDasHosts; ++i) {
        if (reg.entries[i].host == host) {
            reg.entries[i].host = nullptr;
            reg.entries[i].impl = nullptr;
            break;
        }
    }
    UnlockRegistry(reg);
}

[[nodiscard]] DasScriptHostImpl* LookupHostImpl(const DasScriptHost2D* host) noexcept {
    if (host == nullptr) {
        return nullptr;
    }
    HostRegistry& reg = SharedHostRegistry();
    LockRegistry(reg);
    DasScriptHostImpl* found = nullptr;
    for (uint32_t i = 0u; i < kMaxRegisteredDasHosts; ++i) {
        if (reg.entries[i].host == host) {
            found = reg.entries[i].impl;
            break;
        }
    }
    UnlockRegistry(reg);
    return found;
}

} // namespace

DasScriptHost2D::~DasScriptHost2D() {
    Shutdown();
}

Result<void> DasScriptHost2D::Initialize(AllocatorContext allocator) noexcept {
    if (HasPreparedReload()) {
        return m_impl->PendingReloadFailure();
    }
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
    RegisterHostImpl(this, m_impl);
    return Result<void>::Success();
}

void DasScriptHost2D::Shutdown() noexcept {
    UnregisterHostImpl(this);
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
        m_impl->RecordStructuredFailure(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::Schema,
                                        m_impl->active != nullptr ? m_impl->active->sourcePath : "", 0u, 0u,
                                        m_impl->lastDiag);
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::InvalidState, "prepared reload pending", 35u));
    }
    uint64_t badFieldId = 0u;
    Result<void> check =
        m_impl->hasSchema
            ? CheckSchemaTransition(m_impl->schema, candidateSchema, m_impl->lastDiag, sizeof(m_impl->lastDiag),
                                    &badFieldId)
            : ValidateSchemaDesc(candidateSchema, m_impl->lastDiag, sizeof(m_impl->lastDiag), &badFieldId);
    if (check.IsErr()) {
        ++m_impl->bindingFailures;
        m_impl->RecordStructuredFailure(check.Code(), nova::dascript::DiagnosticCategory::Schema,
                                        m_impl->active != nullptr ? m_impl->active->sourcePath : "", 0u, 0u,
                                        m_impl->lastDiag, badFieldId);
        return check;
    }
    // Validate currently held fields against the target schema before committing.
    const uint32_t curCount = m_impl->fields.count <= kMaxScriptFields ? m_impl->fields.count : kMaxScriptFields;
    for (uint32_t i = 0u; i < curCount; ++i) {
        const uint64_t fid = m_impl->fields.entries[i].fieldId;
        const ScriptFieldDesc* field = FindSchemaField(candidateSchema, fid);
        if (IsSchemaTombstone(candidateSchema, fid) || field == nullptr ||
            (field->flags & ScriptFieldWritable) == 0u) {
            ++m_impl->bindingFailures;
            return m_impl->FieldSchemaFailure(fid);
        }
    }
    m_impl->schema = candidateSchema;
    m_impl->hasSchema = true;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    m_impl->ClearStructuredSuccess();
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
    if (HasPreparedReload()) {
        return m_impl->PendingReloadFailure();
    }
    auto built = m_impl->BuildCandidate(moduleName, dasSource, false, nullptr);
    if (built.IsErr()) {
        return built.GetError();
    }
    // Atomic replacement only after isolated candidate succeeded.
    DasProgramCandidate* oldActive = m_impl->active;
    m_impl->active = built.Value();
    ++m_impl->programGeneration;
    m_impl->activeAliases = m_impl->active->aliases;
    m_impl->fields = ScriptFields{};
#if NOVA_DASCRIPT_DEV_INSPECT
    const uint64_t loadNs = m_impl->active->prepareDurationNs;
#endif
    delete oldActive;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    m_impl->ClearStructuredSuccess();
#if NOVA_DASCRIPT_DEV_INSPECT
    m_impl->dev.lastReloadDurationNs = loadNs;
    m_impl->dev.lastReloadGeneration = m_impl->programGeneration;
    m_impl->EmitDevWatch(nova::dascript::DevWatchEventKind::Load, m_impl->programGeneration, loadNs);
#endif
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::PrepareReload(StringView moduleName, StringView dasSource) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    if (m_impl->prepared != nullptr) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "prepared reload candidate already pending");
        m_impl->RecordStructuredFailure(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::RuntimeContract,
                                        m_impl->active != nullptr ? m_impl->active->sourcePath : "", 0u, 0u,
                                        m_impl->lastDiag);
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::InvalidState, "prepared reload already pending", 36u));
    }
    auto built = m_impl->BuildCandidate(moduleName, dasSource, true, nullptr);
    if (built.IsErr()) {
        return built.GetError();
    }
    m_impl->prepared = built.Value();
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    m_impl->ClearStructuredSuccess();
#if NOVA_DASCRIPT_DEV_INSPECT
    m_impl->EmitDevWatch(nova::dascript::DevWatchEventKind::ReloadPrepared, m_impl->programGeneration + 1u,
                         m_impl->prepared->prepareDurationNs, m_impl->prepared->preservedFieldCount,
                         m_impl->prepared->addedFieldCount, m_impl->prepared->droppedFieldCount);
#endif
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::PrepareReloadWithSchema(StringView moduleName, StringView dasSource,
                                                      const ScriptFieldSchemaDesc& candidateSchema) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 1u));
    }
    if (m_impl->prepared != nullptr) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "prepared reload candidate already pending");
        m_impl->RecordStructuredFailure(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::RuntimeContract,
                                        m_impl->active != nullptr ? m_impl->active->sourcePath : "", 0u, 0u,
                                        m_impl->lastDiag);
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::InvalidState, "prepared reload already pending", 36u));
    }
    auto built = m_impl->BuildCandidate(moduleName, dasSource, true, &candidateSchema);
    if (built.IsErr()) {
        return built.GetError();
    }
    m_impl->prepared = built.Value();
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    m_impl->ClearStructuredSuccess();
#if NOVA_DASCRIPT_DEV_INSPECT
    m_impl->EmitDevWatch(nova::dascript::DevWatchEventKind::ReloadPrepared, m_impl->programGeneration + 1u,
                         m_impl->prepared->prepareDurationNs, m_impl->prepared->preservedFieldCount,
                         m_impl->prepared->addedFieldCount, m_impl->prepared->droppedFieldCount);
#endif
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
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t canceledGen = m_impl->programGeneration + 1u;
#endif
        delete m_impl->prepared;
        m_impl->prepared = nullptr;
#if NOVA_DASCRIPT_DEV_INSPECT
        m_impl->EmitDevWatch(nova::dascript::DevWatchEventKind::ReloadCanceled, canceledGen, 0u);
#endif
    }
}

bool DasScriptHost2D::HasPreparedReload() const noexcept {
    return m_impl != nullptr && m_impl->prepared != nullptr;
}

uint32_t DasScriptHost2D::PreparedVersion() const noexcept {
    return (m_impl != nullptr && m_impl->prepared != nullptr) ? m_impl->prepared->version : 0u;
}

uint64_t DasScriptHost2D::ProgramGeneration() const noexcept {
    return (m_impl != nullptr && m_impl->active != nullptr) ? m_impl->programGeneration : 0u;
}

bool DasScriptHost2D::IsProgramGenerationCurrent(uint64_t generation) const noexcept {
    return generation != 0u && generation == ProgramGeneration();
}

Result<void> DasScriptHost2D::ValidateTicketProgramGeneration(uint64_t ticketProgramGen) const noexcept {
    if (m_impl == nullptr || m_impl->active == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "no active daScript program", 53u));
    }
    if (ticketProgramGen == 0u) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidHandle, "zero ticket program generation", 53u));
    }
    if (ticketProgramGen != m_impl->programGeneration) {
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::VersionMismatch, "ticket invalidated by script hot reload", 53u));
    }
    return Result<void>::Success();
}

StringView DasScriptHost2D::PresentationProtocolDigest() const noexcept {
    return StringView(kScriptPresentationProtocolDigestSha256);
}

Result<void> DasScriptHost2D::VerifyPresentationProtocolDigest(StringView expectedDigest) const noexcept {
    if (expectedDigest.IsEmpty() || expectedDigest != StringView(kScriptPresentationProtocolDigestSha256)) {
        if (m_impl != nullptr) {
            ++m_impl->bindingFailures;
            CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "presentation protocol digest mismatch");
        }
        return Result<void>::Failure(
            MakeScriptError(ErrorCode::IncompatibleContent, "presentation protocol digest mismatch", 54u));
    }
    return Result<void>::Success();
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

    if (m_impl->FieldsFrozen()) {
        return m_impl->PendingReloadFailure();
    }
#if NOVA_DASCRIPT_DEV_INSPECT
    const uint64_t tStartNs = m_impl->SampleDevClockNs();
#endif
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
            const uint32_t line = m_impl->active->context->exceptionAt.line;
            const uint32_t col = m_impl->active->context->exceptionAt.column;
            const char* excMsg = exc[0] != '\0' ? exc : "daScript runtime exception";
            m_impl->FormatRuntimeExceptionDiag(m_impl->active->sourcePath, line, col, excMsg);
            m_impl->RecordStructuredFailure(ErrorCode::InvalidState,
                                            nova::dascript::DiagnosticCategory::RuntimeException,
                                            m_impl->active->sourcePath, line, col, excMsg);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = m_impl->SampleDevClockNs();
            m_impl->RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, true);
#endif
            out = ScriptTickOutput{};
            return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "daScript runtime exception", 11u));
        }

        if (candidateFields.overflow) {
            out = ScriptTickOutput{};
            Result<void> res = m_impl->FieldCapacityFailure();
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = m_impl->SampleDevClockNs();
            m_impl->RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, false);
#endif
            return res;
        }
        if (candidateFields.schemaViolation) {
            out = ScriptTickOutput{};
            Result<void> res = m_impl->FieldSchemaFailure(candidateFields.invalidFieldId);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = m_impl->SampleDevClockNs();
            m_impl->RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, false);
#endif
            return res;
        }
        m_impl->fields = candidateFields;
        out = candidateOut;
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
        m_impl->ClearStructuredSuccess();
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tEndNs = m_impl->SampleDevClockNs();
        m_impl->RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, false, false);
#endif
        return Result<void>::Success();
    } catch (...) {
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "C++ exception during daScript Step");
        m_impl->RecordStructuredFailure(ErrorCode::InternalError, nova::dascript::DiagnosticCategory::Internal,
                                        m_impl->active->sourcePath, 0u, 0u, m_impl->lastDiag);
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tEndNs = m_impl->SampleDevClockNs();
        m_impl->RecordStepTiming(tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true, true);
#endif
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
    if (m_impl->FieldsFrozen()) {
        return m_impl->PendingReloadFailure();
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
            const ScriptFieldDesc* field = FindSchemaField(m_impl->schema, kv.fieldId);
            if (IsSchemaTombstone(m_impl->schema, kv.fieldId) || field == nullptr ||
                (field->flags & ScriptFieldWritable) == 0u) {
                return m_impl->FieldSchemaFailure(kv.fieldId);
            }
        }
        candidate.entries[i] = kv;
    }
    candidate.count = n;
    m_impl->fields = candidate;
    // Like ExportState, a successful state transfer may be a rollback. Preserve the
    // script diagnostic until the next invocation, reset or reload reports its own result.
    return Result<void>::Success();
}

Result<void> DasScriptHost2D::Reset() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "DasScriptHost2D not initialized", 15u));
    }
    if (m_impl->FieldsFrozen()) {
        return m_impl->PendingReloadFailure();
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
                const uint32_t line = m_impl->active->context->exceptionAt.line;
                const uint32_t col = m_impl->active->context->exceptionAt.column;
                const char* excMsg = exc[0] != '\0' ? exc : "daScript reset exception";
                m_impl->FormatRuntimeExceptionDiag(m_impl->active->sourcePath, line, col, excMsg);
                m_impl->RecordStructuredFailure(ErrorCode::InvalidState,
                                                nova::dascript::DiagnosticCategory::RuntimeException,
                                                m_impl->active->sourcePath, line, col, excMsg);
                return Result<void>::Failure(MakeScriptError(ErrorCode::InvalidState, "daScript reset exception", 15u));
            }
        } catch (...) {
            CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "C++ exception during daScript Reset");
            m_impl->RecordStructuredFailure(ErrorCode::InternalError, nova::dascript::DiagnosticCategory::Internal,
                                            m_impl->active->sourcePath, 0u, 0u, m_impl->lastDiag);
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
    m_impl->ClearStructuredSuccess();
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

namespace nova::dascript {

bool QueryHostDiagnostic(const nova::runtime2d::DasScriptHost2D& host,
                         StructuredScriptDiagnostic& out) noexcept {
    out = StructuredScriptDiagnostic{};
    const nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host);
    if (impl == nullptr) {
        return false;
    }
    out = impl->lastStructuredDiag;
    return true;
}

#if NOVA_DASCRIPT_DEV_INSPECT
bool InspectHostDevSnapshot(const nova::runtime2d::DasScriptHost2D& host,
                            DevScriptInspectSnapshot& out) noexcept {
    out = DevScriptInspectSnapshot{};
    const nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host);
    if (impl == nullptr) {
        return false;
    }
    out.currentVersion = impl->active != nullptr ? impl->active->version : 0u;
    out.activeGeneration = impl->active != nullptr ? impl->programGeneration : 0u;
    out.boundTypeGuid = impl->hasSchema ? impl->schema.typeGuid : 0u;
    if (impl->active != nullptr) {
        detail::CopyUtf8Bounded(out.activeSourceFile, sizeof(out.activeSourceFile), impl->active->sourcePath);
    }
    out.lastReloadDurationNs = impl->dev.lastReloadDurationNs;
    out.lastReloadGeneration = impl->dev.lastReloadGeneration;
    out.reloadSuccessCount = impl->dev.reloadSuccessCount;
    out.reloadFailureCount = impl->dev.reloadFailureCount;
    out.lastPreservedFieldCount = impl->dev.lastPreservedFieldCount;
    out.lastAddedFieldCount = impl->dev.lastAddedFieldCount;
    out.lastDroppedFieldCount = impl->dev.lastDroppedFieldCount;
    out.stepCount = impl->dev.stepCount;
    out.lastStepDurationNs = impl->dev.lastStepDurationNs;
    out.maxStepDurationNs = impl->dev.maxStepDurationNs;
    out.totalStepDurationNs = impl->dev.totalStepDurationNs;
    out.errorHistoryCount = impl->dev.errorHistoryCount;
    out.totalErrorCount = impl->dev.totalErrorCount;

    const uint32_t liveCount = impl->fields.count <= nova::runtime2d::kMaxScriptFields
                                   ? impl->fields.count
                                   : nova::runtime2d::kMaxScriptFields;
    if (impl->hasSchema) {
        const uint32_t schemaCount = impl->schema.fieldCount <= nova::runtime2d::kMaxScriptFields
                                         ? impl->schema.fieldCount
                                         : nova::runtime2d::kMaxScriptFields;
        for (uint32_t i = 0u; i < schemaCount && out.boundFieldCount < kMaxDevBoundFields; ++i) {
            const nova::runtime2d::ScriptFieldDesc& desc = impl->schema.fields[i];
            DevBoundFieldInfo& dst = out.boundFields[out.boundFieldCount++];
            dst = DevBoundFieldInfo{};
            dst.stableFieldId = desc.stableFieldId;
            dst.exactTypeGuid = desc.exactTypeGuid;
            dst.defaultIntValue = desc.defaultValue;
            dst.intValue = desc.defaultValue;
            dst.flags = desc.flags;
            dst.valueKind = DevFieldValueKind::Int64;
            dst.readOnly = (desc.flags & nova::runtime2d::ScriptFieldWritable) == 0u;
            dst.hasLiveValue = false;
            for (uint32_t j = 0u; j < liveCount; ++j) {
                if (impl->fields.entries[j].fieldId == desc.stableFieldId) {
                    dst.intValue = impl->fields.entries[j].value;
                    dst.hasLiveValue = true;
                    break;
                }
            }
        }
    } else {
        for (uint32_t j = 0u; j < liveCount && out.boundFieldCount < kMaxDevBoundFields; ++j) {
            DevBoundFieldInfo& dst = out.boundFields[out.boundFieldCount++];
            dst = DevBoundFieldInfo{};
            dst.stableFieldId = impl->fields.entries[j].fieldId;
            dst.intValue = impl->fields.entries[j].value;
            dst.valueKind = DevFieldValueKind::Int64;
            dst.hasLiveValue = true;
        }
    }
    return true;
}

bool QueryHostDevErrorHistory(const nova::runtime2d::DasScriptHost2D& host,
                              Span<StructuredScriptDiagnostic> outEntries,
                              uint32_t& outCount) noexcept {
    outCount = 0u;
    const nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host);
    if (impl == nullptr) {
        return false;
    }
    const uint32_t count = impl->dev.errorHistoryCount;
    if (count == 0u) {
        return true;
    }
    if (outEntries.Data() == nullptr || outEntries.Size() < count) {
        return false;
    }
    const uint32_t oldest = (impl->dev.errorHistoryHead + kMaxDevErrorHistory - count) % kMaxDevErrorHistory;
    for (uint32_t i = 0u; i < count; ++i) {
        outEntries[i] = impl->dev.errorHistory[(oldest + i) % kMaxDevErrorHistory];
    }
    outCount = count;
    return true;
}

void ResetHostDevErrorHistory(const nova::runtime2d::DasScriptHost2D& host) noexcept {
    if (nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host)) {
        impl->dev.errorHistoryHead = 0u;
        impl->dev.errorHistoryCount = 0u;
        impl->dev.totalErrorCount = 0u;
    }
}

bool RegisterHostDevWatch(const nova::runtime2d::DasScriptHost2D& host,
                          DevWatchCallback callback, void* userData) noexcept {
    nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host);
    if (impl == nullptr) {
        return false;
    }
    impl->dev.watchCallback = callback;
    impl->dev.watchUserData = userData;
    return true;
}

void UnregisterHostDevWatch(const nova::runtime2d::DasScriptHost2D& host) noexcept {
    if (nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host)) {
        impl->dev.watchCallback = nullptr;
        impl->dev.watchUserData = nullptr;
    }
}

bool SetHostDevClock(const nova::runtime2d::DasScriptHost2D& host,
                     DevMonotonicClockFn clockFn, void* userData) noexcept {
    nova::runtime2d::DasScriptHostImpl* impl = nova::runtime2d::LookupHostImpl(&host);
    if (impl == nullptr) {
        return false;
    }
    impl->dev.clockFn = clockFn;
    impl->dev.clockUserData = userData;
    return true;
}
#endif

} // namespace nova::dascript
