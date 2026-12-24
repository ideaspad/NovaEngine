#include "wire07_binding_host.hpp"

#include <new>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dascript_reload.hpp"
#include "wire07_schema_def.hpp"

struct NovaPlayerHudState {
    nova::wire07::Wire07BindingHostImpl* impl = nullptr;
    uint64_t generation = 0u;
};

namespace nova::wire07 {

struct Wire07BindingHostImpl {
    static constexpr reload::ProgramId kHudProgramId = 701u;
    static constexpr reload::EventId kHudActionEventId = 707u;
    static constexpr uint64_t kHostImplMagic = UINT64_C(0x573037484F535431);
    static constexpr int64_t kMinActionDelta = 0;
    static constexpr int64_t kMaxActionDelta = 999;

    AllocatorContext allocator;
    ClassDB classDb;
    reload::ReloadSession session;
    reload::InstanceHandle instance{};
    TypeID hudTypeId = kInvalidTypeId;
    MethodID applyActionMethodId = kInvalidMethodId;
    MethodID computeRatingMethodId = kInvalidMethodId;
    StringName applyActionName{};
    StringName computeRatingName{};
    uint64_t schemaHash = 0u;
    uint32_t schemaBytes = 0u;
    uint32_t prologueBytes = 0u;
    uint64_t magic = kHostImplMagic;
    uint64_t generation = 0u;
    bool initialized = false;
    bool allPropertiesMatched = false;
    bool allMethodsMatched = false;
    bool allEnumsMatched = false;
    NovaPlayerHudState cHandle{};
    reload::ReloadDiagnostic lastDiag{};

    explicit Wire07BindingHostImpl(AllocatorContext alloc) noexcept
        : allocator(alloc), classDb(alloc), session(alloc) {
        cHandle.impl = this;
        cHandle.generation = 0u;
    }
};

namespace {

namespace gen = ::nova::generated::das_bindings;

constexpr size_t kMaxLiveHosts = 64u;

struct LiveHandleSlot {
    const NovaPlayerHudState* handle = nullptr;
    Wire07BindingHostImpl* impl = nullptr;
    uint64_t generation = 0u;
};

struct LiveHandleRegistry {
    LiveHandleSlot slots[kMaxLiveHosts]{};
    uint64_t nextGeneration = 1u;
};

LiveHandleRegistry g_liveHandles{};

[[nodiscard]] bool IsHostReady(const Wire07BindingHostImpl* impl) noexcept {
    return impl != nullptr && impl->magic == Wire07BindingHostImpl::kHostImplMagic && impl->initialized &&
           impl->generation != 0u && impl->cHandle.impl == impl && impl->cHandle.generation == impl->generation;
}

[[nodiscard]] bool RegisterLiveHandle(const NovaPlayerHudState* handle, Wire07BindingHostImpl* impl,
                                      uint64_t& outGeneration) noexcept {
    outGeneration = 0u;
    if (handle == nullptr || impl == nullptr) {
        return false;
    }
    size_t freeIdx = kMaxLiveHosts;
    for (size_t i = 0u; i < kMaxLiveHosts; ++i) {
        if (g_liveHandles.slots[i].handle == handle || g_liveHandles.slots[i].impl == impl) {
            return false;
        }
        if (freeIdx == kMaxLiveHosts && g_liveHandles.slots[i].handle == nullptr) {
            freeIdx = i;
        }
    }
    if (freeIdx == kMaxLiveHosts) {
        return false;
    }
    uint64_t genVal = g_liveHandles.nextGeneration++;
    if (genVal == 0u) {
        genVal = g_liveHandles.nextGeneration++;
    }
    g_liveHandles.slots[freeIdx] = LiveHandleSlot{handle, impl, genVal};
    outGeneration = genVal;
    return true;
}

void UnregisterLiveHandle(const NovaPlayerHudState* handle, const Wire07BindingHostImpl* impl) noexcept {
    for (size_t i = 0u; i < kMaxLiveHosts; ++i) {
        if ((handle != nullptr && g_liveHandles.slots[i].handle == handle) ||
            (impl != nullptr && g_liveHandles.slots[i].impl == impl)) {
            g_liveHandles.slots[i] = LiveHandleSlot{};
        }
    }
}

[[nodiscard]] Wire07BindingHostImpl* ResolveLiveHost(NovaPlayerHudState* handle) noexcept {
    if (handle == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxLiveHosts; ++i) {
        if (g_liveHandles.slots[i].handle == handle) {
            Wire07BindingHostImpl* impl = g_liveHandles.slots[i].impl;
            const uint64_t expectedGen = g_liveHandles.slots[i].generation;
            if (!IsHostReady(impl) || impl->generation != expectedGen || handle->impl != impl ||
                handle->generation != expectedGen || impl->session.InstanceState(impl->instance) == nullptr) {
                return nullptr;
            }
            return impl;
        }
    }
    return nullptr;
}

[[nodiscard]] const Wire07BindingHostImpl* ResolveLiveHost(const NovaPlayerHudState* handle) noexcept {
    if (handle == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxLiveHosts; ++i) {
        if (g_liveHandles.slots[i].handle == handle) {
            const Wire07BindingHostImpl* impl = g_liveHandles.slots[i].impl;
            const uint64_t expectedGen = g_liveHandles.slots[i].generation;
            if (!IsHostReady(impl) || impl->generation != expectedGen || handle->impl != impl ||
                handle->generation != expectedGen || impl->session.InstanceState(impl->instance) == nullptr) {
                return nullptr;
            }
            return impl;
        }
    }
    return nullptr;
}

void CopyCStringBounded(char* dst, size_t dstCap, const char* src, size_t srcCap) noexcept {
    if (dst == nullptr || dstCap == 0u) {
        return;
    }
    dst[0] = '\0';
    if (src == nullptr || srcCap == 0u) {
        return;
    }
    const size_t maxCopy = (dstCap - 1u) < srcCap ? (dstCap - 1u) : srcCap;
    size_t len = 0u;
    while (len < maxCopy && src[len] != '\0') {
        dst[len] = src[len];
        ++len;
    }
    dst[len] = '\0';
}

void CopyStringViewBounded(char* dst, size_t dstCap, StringView src) noexcept {
    if (dst == nullptr || dstCap == 0u) {
        return;
    }
    dst[0] = '\0';
    if (src.Data() == nullptr || src.Size() == 0u) {
        return;
    }
    const size_t n = src.Size() < (dstCap - 1u) ? src.Size() : (dstCap - 1u);
    memcpy(dst, src.Data(), n);
    dst[n] = '\0';
}

[[nodiscard]] bool HasEmbeddedNul(StringView sv) noexcept {
    return sv.Data() != nullptr && sv.Size() > 0u && memchr(sv.Data(), 0, sv.Size()) != nullptr;
}

[[nodiscard]] bool CheckedAddI64(int64_t a, int64_t b, int64_t& out) noexcept {
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool CheckedMulI64(int64_t a, int64_t b, int64_t& out) noexcept {
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    if ((a == -1 && b == INT64_MIN) || (b == -1 && a == INT64_MIN)) {
        return false;
    }
    if (a > 0) {
        if (b > 0) {
            if (a > INT64_MAX / b) return false;
        } else {
            if (b < INT64_MIN / a) return false;
        }
    } else {
        if (b > 0) {
            if (a < INT64_MIN / b) return false;
        } else {
            if (a < INT64_MAX / b) return false;
        }
    }
    out = a * b;
    return true;
}

void CopyError(const Error& err, Wire07Diag& out) noexcept {
    out = Wire07Diag{};
    out.code = err.code;
    CopyStringViewBounded(out.detail, sizeof(out.detail), err.message);
}

void CopyReloadDiag(const reload::ReloadDiagnostic& src, Wire07Diag& out) noexcept {
    out = Wire07Diag{};
    out.code = src.error.code;
    out.line = src.line;
    out.fieldId = src.fieldId;
    CopyCStringBounded(out.detail, sizeof(out.detail), src.detail, sizeof(src.detail));
}

uint32_t PropertyFlagsToMask(PropertyFlags flags) noexcept {
    uint32_t mask = 0u;
    if (HasFlag(flags, PropertyFlags::Readable)) mask |= (1u << 0);
    if (HasFlag(flags, PropertyFlags::Writable)) mask |= (1u << 1);
    if (HasFlag(flags, PropertyFlags::Export)) mask |= (1u << 2);
    if (HasFlag(flags, PropertyFlags::Observe)) mask |= (1u << 3);
    if (HasFlag(flags, PropertyFlags::Transient)) mask |= (1u << 4);
    if (HasFlag(flags, PropertyFlags::Save)) mask |= (1u << 5);
    if (HasFlag(flags, PropertyFlags::Replicated)) mask |= (1u << 6);
    if (HasFlag(flags, PropertyFlags::Animatable)) mask |= (1u << 7);
    return mask;
}

const char* VariantTypeNameStr(VariantType t) noexcept {
    switch (t) {
        case VariantType::Nil: return "Nil";
        case VariantType::Bool: return "Bool";
        case VariantType::Int64: return "Int64";
        case VariantType::Float64: return "Float64";
        case VariantType::String: return "String";
        case VariantType::StringName: return "StringName";
        default: return "Other";
    }
}

Result<Variant> ReadFieldFromInstance(const void* rawSelf, uint64_t fieldId, VariantType expectedType) noexcept {
    const auto* impl = static_cast<const Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("invalid or uninitialized host"), 0});
    }
    if (fieldId == 0u) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("zero stableFieldId"), 0});
    }
    const reload::StateInstance* state = impl->session.InstanceState(impl->instance);
    if (state == nullptr) {
        return Result<Variant>::Failure(
            Error{ErrorCode::NotFound, StringView("WIRE07.Bind"), StringView("missing script instance"), 0});
    }
    const Variant* value = state->Find(fieldId);
    if (value == nullptr) {
        return Result<Variant>::Failure(
            Error{ErrorCode::NotFound, StringView("WIRE07.Bind"), StringView("missing field in active state"), 0});
    }
    if (value->Type() != expectedType) {
        return Result<Variant>::Failure(
            Error{ErrorCode::IncompatibleContent, StringView("WIRE07.Bind"), StringView("field type mismatch"), 0});
    }
    return Result<Variant>::Success(*value);
}

Result<void> WriteIntFieldViaScript(void* rawSelf, int32_t opcodeBase, int64_t value) noexcept {
    auto* impl = static_cast<Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("invalid or uninitialized host"), 0});
    }
    if (opcodeBase < 10000 || opcodeBase > 40000 || (opcodeBase % 10000) != 0) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("invalid setter opcode base"), 0});
    }
    if (value < 0 || value >= 9999) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("setter value out of range"), 0});
    }
    if (impl->session.InstanceState(impl->instance) == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("WIRE07.Bind"), StringView("missing script instance"), 0});
    }
    reload::ClearDiagnostic(impl->lastDiag);
    const int32_t encoded = opcodeBase + static_cast<int32_t>(value);
    const Result<int32_t> res =
        impl->session.Call(impl->instance, reload::kDaScriptClick, encoded, &impl->lastDiag);
    if (res.IsErr()) {
        return Result<void>::Failure(res.GetError());
    }
    return Result<void>::Success();
}

Result<void> WriteBoolFieldViaScript(void* rawSelf, int32_t opcodeFalse, bool value) noexcept {
    auto* impl = static_cast<Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("invalid or uninitialized host"), 0});
    }
    if (opcodeFalse != 50000 && opcodeFalse != 60000) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("invalid bool setter opcode"), 0});
    }
    if (impl->session.InstanceState(impl->instance) == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("WIRE07.Bind"), StringView("missing script instance"), 0});
    }
    reload::ClearDiagnostic(impl->lastDiag);
    const int32_t encoded = opcodeFalse + (value ? 1 : 0);
    const Result<int32_t> res =
        impl->session.Call(impl->instance, reload::kDaScriptClick, encoded, &impl->lastDiag);
    if (res.IsErr()) {
        return Result<void>::Failure(res.GetError());
    }
    return Result<void>::Success();
}

// Property getters & setters bound to generated FieldIds from das_bindings.hpp!
Result<Variant> GetScore(const void* s) noexcept {
    return ReadFieldFromInstance(s, gen::PlayerHudStateFieldIds::kScore, VariantType::Int64);
}
Result<void> SetScore(void* s, const Variant& v) noexcept {
    int64_t x = 0;
    if (!v.TryGetInt64(x)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Int64 required"), 0});
    }
    return WriteIntFieldViaScript(s, 20000, x);
}

Result<Variant> GetHp(const void* s) noexcept {
    return ReadFieldFromInstance(s, gen::PlayerHudStateFieldIds::kHp, VariantType::Int64);
}
Result<void> SetHp(void* s, const Variant& v) noexcept {
    int64_t x = 0;
    if (!v.TryGetInt64(x)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Int64 required"), 0});
    }
    return WriteIntFieldViaScript(s, 30000, x);
}

Result<Variant> GetCombo(const void* s) noexcept {
    return ReadFieldFromInstance(s, gen::PlayerHudStateFieldIds::kCombo, VariantType::Int64);
}
Result<void> SetCombo(void* s, const Variant& v) noexcept {
    int64_t x = 0;
    if (!v.TryGetInt64(x)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Int64 required"), 0});
    }
    return WriteIntFieldViaScript(s, 40000, x);
}

Result<Variant> GetAlive(const void* s) noexcept {
    return ReadFieldFromInstance(s, gen::PlayerHudStateFieldIds::kAlive, VariantType::Bool);
}
Result<void> SetAlive(void* s, const Variant& v) noexcept {
    bool b = false;
    if (!v.TryGetBool(b)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Bool required"), 0});
    }
    return WriteBoolFieldViaScript(s, 60000, b);
}

Result<Variant> GetShield(const void* s) noexcept {
    return ReadFieldFromInstance(s, gen::PlayerHudStateFieldIds::kShield, VariantType::Bool);
}
Result<void> SetShield(void* s, const Variant& v) noexcept {
    bool b = false;
    if (!v.TryGetBool(b)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Bool required"), 0});
    }
    return WriteBoolFieldViaScript(s, 50000, b);
}

Result<Variant> GetBonus(const void* s) noexcept {
    return ReadFieldFromInstance(s, gen::PlayerHudStateFieldIds::kBonus, VariantType::Int64);
}
Result<void> SetBonus(void* s, const Variant& v) noexcept {
    int64_t x = 0;
    if (!v.TryGetInt64(x)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Int64 required"), 0});
    }
    return WriteIntFieldViaScript(s, 10000, x);
}

[[nodiscard]] bool IsValidActionMode(int64_t modeRaw) noexcept {
    return modeRaw == static_cast<int64_t>(gen::ActionMode::Penalty) ||
           modeRaw == static_cast<int64_t>(gen::ActionMode::Normal) ||
           modeRaw == static_cast<int64_t>(gen::ActionMode::Boost);
}

[[nodiscard]] bool TryEncodeActionArg(int64_t modeRaw, int64_t deltaRaw, int32_t& outEncoded) noexcept {
    outEncoded = 0;
    if (!IsValidActionMode(modeRaw)) {
        return false;
    }
    if (deltaRaw < Wire07BindingHostImpl::kMinActionDelta || deltaRaw > Wire07BindingHostImpl::kMaxActionDelta) {
        return false;
    }
    const int32_t d = static_cast<int32_t>(deltaRaw);
    if (modeRaw == static_cast<int64_t>(gen::ActionMode::Boost)) {
        outEncoded = 2000 + d;
        return true;
    }
    if (modeRaw == static_cast<int64_t>(gen::ActionMode::Penalty)) {
        outEncoded = -(1000 + d);
        return true;
    }
    outEncoded = 1000 + d;
    return true;
}

Result<Variant> ApplyActionVariant(void* rawSelf, Span<const Variant> args) noexcept {
    auto* impl = static_cast<Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("invalid or uninitialized host"), 0});
    }
    if (args.Size() != 2u) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("ApplyAction expects 2 args"), 0});
    }
    int64_t modeRaw = 0;
    int64_t deltaRaw = 0;
    if (!args[0].TryGetInt64(modeRaw) || !args[1].TryGetInt64(deltaRaw)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Int64 args required"), 0});
    }
    int32_t encoded = 0;
    if (!TryEncodeActionArg(modeRaw, deltaRaw, encoded)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"),
                                              StringView("ApplyAction mode or delta out of bounds"), 0});
    }
    reload::ClearDiagnostic(impl->lastDiag);
    const Result<uint32_t> delivered =
        impl->session.DispatchCallback(Wire07BindingHostImpl::kHudActionEventId, encoded, &impl->lastDiag);
    if (delivered.IsErr()) {
        return Result<Variant>::Failure(delivered.GetError());
    }
    if (delivered.Value() != 1u) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("unexpected delivery count"), 0});
    }
    return ReadFieldFromInstance(impl, gen::PlayerHudStateFieldIds::kScore, VariantType::Int64);
}

void ApplyActionPtr(void* rawSelf, const void* const* rawArgs, void* rawRet) noexcept {
    auto* impl = static_cast<Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return;
    }
    if (rawArgs == nullptr || rawRet == nullptr || rawArgs[0] == nullptr || rawArgs[1] == nullptr) {
        reload::SetDiagnostic(impl->lastDiag, ErrorCode::InvalidArgument, reload::ReloadPhase::Call,
                              StringView("ApplyActionPtr null argument or return slot"),
                              Wire07BindingHostImpl::kHudProgramId);
        return;
    }
    const int64_t modeRaw = *static_cast<const int64_t*>(rawArgs[0]);
    const int64_t deltaRaw = *static_cast<const int64_t*>(rawArgs[1]);
    int32_t encoded = 0;
    if (!TryEncodeActionArg(modeRaw, deltaRaw, encoded)) {
        reload::SetDiagnostic(impl->lastDiag, ErrorCode::InvalidArgument, reload::ReloadPhase::Call,
                              StringView("ApplyActionPtr mode or delta out of bounds"),
                              Wire07BindingHostImpl::kHudProgramId);
        return;
    }
    reload::ClearDiagnostic(impl->lastDiag);
    const Result<uint32_t> delivered =
        impl->session.DispatchCallback(Wire07BindingHostImpl::kHudActionEventId, encoded, &impl->lastDiag);
    if (delivered.IsErr()) {
        if (impl->lastDiag.error.code == ErrorCode::Ok) {
            reload::SetDiagnostic(impl->lastDiag, delivered.Code(), reload::ReloadPhase::Call,
                                  delivered.GetError().message, Wire07BindingHostImpl::kHudProgramId);
        }
        return;
    }
    if (delivered.Value() != 1u) {
        reload::SetDiagnostic(impl->lastDiag, ErrorCode::InvalidState, reload::ReloadPhase::Call,
                              StringView("unexpected delivery count"), Wire07BindingHostImpl::kHudProgramId);
        return;
    }
    const Result<Variant> scoreRes =
        ReadFieldFromInstance(impl, gen::PlayerHudStateFieldIds::kScore, VariantType::Int64);
    int64_t outScore = 0;
    if (scoreRes.IsErr() || !scoreRes.Value().TryGetInt64(outScore)) {
        reload::SetDiagnostic(impl->lastDiag,
                              scoreRes.IsErr() ? scoreRes.Code() : ErrorCode::IncompatibleContent,
                              reload::ReloadPhase::Call, StringView("failed to read score after ApplyAction"),
                              Wire07BindingHostImpl::kHudProgramId);
        return;
    }
    *static_cast<int64_t*>(rawRet) = outScore;
}

Result<int64_t> ComputeRatingCore(const Wire07BindingHostImpl* impl, int64_t weight) noexcept {
    if (!IsHostReady(impl)) {
        return Result<int64_t>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("invalid or uninitialized host"), 0});
    }
    int64_t score = 0;
    int64_t combo = 0;
    int64_t bonus = 0;
    const Result<Variant> sRes = ReadFieldFromInstance(impl, gen::PlayerHudStateFieldIds::kScore, VariantType::Int64);
    if (sRes.IsErr() || !sRes.Value().TryGetInt64(score)) {
        return Result<int64_t>::Failure(sRes.IsErr() ? sRes.GetError()
                                                     : Error{ErrorCode::IncompatibleContent, StringView("WIRE07.Bind"),
                                                             StringView("invalid score field"), 0});
    }
    const Result<Variant> cRes = ReadFieldFromInstance(impl, gen::PlayerHudStateFieldIds::kCombo, VariantType::Int64);
    if (cRes.IsErr() || !cRes.Value().TryGetInt64(combo)) {
        return Result<int64_t>::Failure(cRes.IsErr() ? cRes.GetError()
                                                     : Error{ErrorCode::IncompatibleContent, StringView("WIRE07.Bind"),
                                                             StringView("invalid combo field"), 0});
    }
    const Result<Variant> bRes = ReadFieldFromInstance(impl, gen::PlayerHudStateFieldIds::kBonus, VariantType::Int64);
    if (bRes.IsErr() || !bRes.Value().TryGetInt64(bonus)) {
        return Result<int64_t>::Failure(bRes.IsErr() ? bRes.GetError()
                                                     : Error{ErrorCode::IncompatibleContent, StringView("WIRE07.Bind"),
                                                             StringView("invalid bonus field"), 0});
    }
    int64_t weightedScore = 0;
    int64_t comboTerm = 0;
    int64_t sum1 = 0;
    int64_t total = 0;
    if (!CheckedMulI64(score, weight, weightedScore) || !CheckedMulI64(combo, INT64_C(10), comboTerm) ||
        !CheckedAddI64(weightedScore, comboTerm, sum1) || !CheckedAddI64(sum1, bonus, total)) {
        return Result<int64_t>::Failure(
            Error{ErrorCode::Overflow, StringView("WIRE07.Bind"), StringView("ComputeRating int64 overflow"), 0});
    }
    return Result<int64_t>::Success(total);
}

Result<Variant> ComputeRatingVariant(void* rawSelf, Span<const Variant> args) noexcept {
    const auto* impl = static_cast<const Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Bind"), StringView("invalid or uninitialized host"), 0});
    }
    if (args.Size() != 1u) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("ComputeRating expects 1 arg"), 0});
    }
    int64_t weight = 2;
    if (!args[0].TryGetInt64(weight)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Bind"), StringView("Int64 weight required"), 0});
    }
    const Result<int64_t> rating = ComputeRatingCore(impl, weight);
    if (rating.IsErr()) {
        return Result<Variant>::Failure(rating.GetError());
    }
    return Result<Variant>::Success(Variant::FromInt64(rating.Value()));
}

void ComputeRatingPtr(void* rawSelf, const void* const* rawArgs, void* rawRet) noexcept {
    auto* impl = static_cast<Wire07BindingHostImpl*>(rawSelf);
    if (!IsHostReady(impl)) {
        return;
    }
    if (rawArgs == nullptr || rawRet == nullptr || rawArgs[0] == nullptr) {
        reload::SetDiagnostic(impl->lastDiag, ErrorCode::InvalidArgument, reload::ReloadPhase::Call,
                              StringView("ComputeRatingPtr null argument or return slot"),
                              Wire07BindingHostImpl::kHudProgramId);
        return;
    }
    const int64_t weight = *static_cast<const int64_t*>(rawArgs[0]);
    const Result<int64_t> rating = ComputeRatingCore(impl, weight);
    if (rating.IsErr()) {
        reload::SetDiagnostic(impl->lastDiag, rating.Code(), reload::ReloadPhase::Call, rating.GetError().message,
                              Wire07BindingHostImpl::kHudProgramId);
        return;
    }
    *static_cast<int64_t*>(rawRet) = rating.Value();
}

// Assemble daScript prologue purely from generated das_bindings.hpp tables (single source of truth).
[[nodiscard]] bool BuildGeneratedDasSource(String& outSource, StringView logicBody, uint32_t& outPrologueBytes) noexcept {
    outSource.Clear();
    outPrologueBytes = 0u;
    if (logicBody.Data() == nullptr || logicBody.IsEmpty() || HasEmbeddedNul(logicBody)) {
        return false;
    }
    if (!outSource.TryAppend(StringView("options gen2\nrequire nova_reload\n\n"))) {
        return false;
    }

    // Emit stableFieldId getters from nova::generated::das_bindings::kTypes[0].properties.
    if constexpr (gen::kTypeCount < 1u) {
        return false;
    }
    const gen::TypeBinding& hudType = gen::kTypes[0];
    if (hudType.property_count > 0u && hudType.properties == nullptr) {
        return false;
    }
    char lineBuf[256]{};
    for (uint32_t i = 0u; i < hudType.property_count; ++i) {
        const gen::PropertyBinding& p = hudType.properties[i];
        if (p.name == nullptr || p.name[0] == '\0' || p.stable_field_id == 0u) {
            return false;
        }
        const int n = snprintf(lineBuf, sizeof(lineBuf), "def gen_field_%s() : uint64 { return %lluul; }\n",
                               p.name, static_cast<unsigned long long>(p.stable_field_id));
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(lineBuf)) {
            return false;
        }
        if (!outSource.TryAppend(StringView(lineBuf, static_cast<size_t>(n)))) {
            return false;
        }
    }

    // Emit enum constant getters from nova::generated::das_bindings::kEnums.
    for (uint32_t e = 0u; e < gen::kEnumCount; ++e) {
        const gen::EnumBinding& eb = gen::kEnums[e];
        if (eb.name == nullptr || eb.name[0] == '\0' || (eb.value_count > 0u && eb.values == nullptr)) {
            return false;
        }
        for (uint32_t v = 0u; v < eb.value_count; ++v) {
            const gen::EnumValueBinding& ev = eb.values[v];
            if (ev.name == nullptr || ev.name[0] == '\0') {
                return false;
            }
            const int n = snprintf(lineBuf, sizeof(lineBuf), "def gen_enum_%s_%s() : int { return %lld; }\n",
                                   eb.name, ev.name, static_cast<long long>(ev.value));
            if (n <= 0 || static_cast<size_t>(n) >= sizeof(lineBuf)) {
                return false;
            }
            if (!outSource.TryAppend(StringView(lineBuf, static_cast<size_t>(n)))) {
                return false;
            }
        }
    }

    if (!outSource.TryAppend(StringView("\n"))) {
        return false;
    }
    if (outSource.View().Size() > UINT32_MAX) {
        return false;
    }
    outPrologueBytes = static_cast<uint32_t>(outSource.View().Size());
    return outSource.TryAppend(logicBody);
}

void WriteMismatchDiag(Wire07Diag* outDiag, ErrorCode code, uint64_t fieldId, const char* text) noexcept {
    if (outDiag == nullptr) {
        return;
    }
    *outDiag = Wire07Diag{};
    outDiag->code = code;
    outDiag->fieldId = fieldId;
    if (text != nullptr) {
        CopyCStringBounded(outDiag->detail, sizeof(outDiag->detail), text, strlen(text));
    }
}

bool AuditGeneratedTableAgainstClassDb(const ClassDB& db, TypeID typeId, bool& outPropsOk, bool& outMethodsOk,
                                       bool& outEnumsOk, Wire07Diag* outFirstMismatch = nullptr) noexcept {
    outPropsOk = false;
    outMethodsOk = false;
    outEnumsOk = false;
    if constexpr (gen::kTypeCount != 1u) {
        WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u, "generated kTypeCount != 1");
        return false;
    }
    const gen::TypeBinding& gType = gen::kTypes[0];
    const TypeInfo* rType = db.FindById(typeId);
    if (rType == nullptr || gType.name == nullptr || rType->typeGuid != gType.type_guid ||
        rType->name.View() != StringView(gType.name) || rType->schemaVersion != gType.schema_version ||
        rType->properties.Size() != gType.property_count || rType->methods.Size() != gType.method_count ||
        rType->tombstoneFieldIds.Size() != gType.tombstone_count) {
        WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                          "generated TypeBinding header/counts diverged from ClassDB");
        return false;
    }
    if ((gType.property_count > 0u && gType.properties == nullptr) ||
        (gType.method_count > 0u && gType.methods == nullptr) ||
        (gType.tombstone_count > 0u && gType.tombstone_field_ids == nullptr)) {
        WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                          "generated TypeBinding contains null table pointer");
        return false;
    }
    const bool validLayout = gType.size > 0u && gType.alignment > 0u &&
                             (gType.alignment & (gType.alignment - 1u)) == 0u &&
                             (gType.size % gType.alignment) == 0u;
    if (!validLayout || rType->size != gType.size || rType->alignment != gType.alignment ||
        rType->isTriviallyRelocatable != gType.trivially_relocatable) {
        WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                          "generated TypeBinding layout (size/alignment/relocatable) diverged from ClassDB");
        return false;
    }

    bool propsOk = true;
    for (uint32_t i = 0u; i < gType.property_count; ++i) {
        const gen::PropertyBinding& gp = gType.properties[i];
        if (gp.stable_field_id == 0u || gp.name == nullptr || gp.type_name == nullptr) {
            propsOk = false;
            WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, gp.stable_field_id,
                              "invalid generated property descriptor (zero fieldId or null name/type)");
            break;
        }
        const PropertyInfo* rp = db.FindProperty(typeId, gp.stable_field_id);
        if (rp == nullptr || rp->name.View() != StringView(gp.name) ||
            StringView(VariantTypeNameStr(rp->variantType)) != StringView(gp.type_name) ||
            rp->exactTypeGuid != gp.exact_type_guid || PropertyFlagsToMask(rp->flags) != gp.flags) {
            propsOk = false;
            WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, gp.stable_field_id,
                              "property descriptor mismatch (type/exactTypeGuid/flags/name)");
            break;
        }
    }
    if (propsOk) {
        for (uint32_t i = 0u; i < gType.tombstone_count; ++i) {
            const uint64_t tbId = gType.tombstone_field_ids[i];
            if (tbId == 0u || !db.IsTombstoneFieldId(typeId, tbId) || db.FindProperty(typeId, tbId) != nullptr) {
                propsOk = false;
                WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, tbId,
                                  "tombstoneFieldId mismatch or active reuse");
                break;
            }
        }
    }
    outPropsOk = propsOk;

    bool methodsOk = true;
    for (uint32_t i = 0u; i < gType.method_count; ++i) {
        const gen::MethodBinding* gm = gType.methods[i];
        if (gm == nullptr || gm->name == nullptr || gm->return_type == nullptr ||
            (gm->param_count > 0u && gm->parameters == nullptr)) {
            methodsOk = false;
            WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                              "null or malformed generated MethodBinding");
            break;
        }
        bool matched = false;
        for (size_t m = 0u; m < rType->methods.Size(); ++m) {
            const MethodInfo* rm = rType->methods.TryGet(m);
            if (rm == nullptr || rm->name.View() != StringView(gm->name) ||
                StringView(VariantTypeNameStr(rm->returnType)) != StringView(gm->return_type) ||
                rm->returnTypeGuid != gm->return_type_guid || rm->parameters.Size() != gm->param_count ||
                rm->hasSideEffects != gm->has_side_effects) {
                continue;
            }
            bool paramsOk = true;
            for (uint32_t p = 0u; p < gm->param_count; ++p) {
                const ParameterInfo* rp = rm->parameters.TryGet(p);
                const gen::ParameterBinding& gp = gm->parameters[p];
                if (rp == nullptr || gp.name == nullptr || gp.type_name == nullptr ||
                    rp->name.View() != StringView(gp.name) ||
                    StringView(VariantTypeNameStr(rp->variantType)) != StringView(gp.type_name) ||
                    rp->exactTypeGuid != gp.exact_type_guid || rp->enumTypeGuid != gp.enum_type_guid ||
                    rp->isMutableRef != gp.mutable_ref) {
                    paramsOk = false;
                    break;
                }
            }
            if (paramsOk) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            methodsOk = false;
            if (propsOk) {
                WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                                  "method signature mismatch between generated header and ClassDB");
            }
            break;
        }
    }
    outMethodsOk = methodsOk;

    bool enumsOk = (gen::kEnumCount == db.EnumCount());
    for (uint32_t e = 0u; enumsOk && e < gen::kEnumCount; ++e) {
        const gen::EnumBinding& ge = gen::kEnums[e];
        const EnumInfo* re = db.FindEnumByGuid(ge.enum_guid);
        if (re == nullptr || ge.name == nullptr || re->name.View() != StringView(ge.name) ||
            re->values.Size() != ge.value_count || (ge.value_count > 0u && ge.values == nullptr)) {
            enumsOk = false;
            if (propsOk && methodsOk) {
                WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                                  "enum descriptor mismatch between generated header and ClassDB");
            }
            break;
        }
        for (uint32_t v = 0u; v < ge.value_count; ++v) {
            const gen::EnumValueBinding& gev = ge.values[v];
            bool foundVal = false;
            if (gev.name != nullptr) {
                for (size_t rv = 0u; rv < re->values.Size(); ++rv) {
                    const EnumValueInfo* rev = re->values.TryGet(rv);
                    if (rev != nullptr && rev->name.View() == StringView(gev.name) && rev->value == gev.value) {
                        foundVal = true;
                        break;
                    }
                }
            }
            if (!foundVal) {
                enumsOk = false;
                if (propsOk && methodsOk) {
                    WriteMismatchDiag(outFirstMismatch, ErrorCode::IncompatibleContent, 0u,
                                      "enum member value mismatch between generated header and ClassDB");
                }
                break;
            }
        }
    }
    outEnumsOk = enumsOk;
    return outPropsOk && outMethodsOk && outEnumsOk;
}

} // namespace

Wire07BindingHost::~Wire07BindingHost() { Shutdown(); }

void Wire07BindingHost::Shutdown() noexcept {
    if (m_impl != nullptr) {
        UnregisterLiveHandle(&m_impl->cHandle, m_impl);
        m_impl->initialized = false;
        m_impl->magic = 0u;
        m_impl->generation = 0u;
        m_impl->cHandle.impl = nullptr;
        m_impl->cHandle.generation = 0u;
        m_impl->~Wire07BindingHostImpl();
        m_allocator.DeallocateRaw(m_impl, sizeof(Wire07BindingHostImpl), alignof(Wire07BindingHostImpl));
        m_impl = nullptr;
    }
    m_allocator = AllocatorContext{};
}

Result<void> Wire07BindingHost::Initialize(AllocatorContext allocator, StringView logicBodySource,
                                           Wire07Diag& outDiag) noexcept {
    Shutdown();
    outDiag = Wire07Diag{};
    if (!allocator.IsValid() || logicBodySource.Data() == nullptr || logicBodySource.IsEmpty() ||
        HasEmbeddedNul(logicBodySource)) {
        const Error err{ErrorCode::InvalidArgument, StringView("WIRE07.Host"), StringView("invalid init args"), 0};
        CopyError(err, outDiag);
        return Result<void>::Failure(err);
    }
    void* mem = allocator.AllocateRaw(sizeof(Wire07BindingHostImpl), alignof(Wire07BindingHostImpl));
    if (mem == nullptr) {
        const Error err{ErrorCode::OutOfMemory, StringView("WIRE07.Host"), StringView("alloc host impl failed"), 0};
        CopyError(err, outDiag);
        return Result<void>::Failure(err);
    }
    m_allocator = allocator;
    m_impl = ::new (mem) Wire07BindingHostImpl(allocator);

    Wire07PropertyHooks hooks{};
    hooks.getScore = &GetScore;
    hooks.setScore = &SetScore;
    hooks.getHp = &GetHp;
    hooks.setHp = &SetHp;
    hooks.getCombo = &GetCombo;
    hooks.setCombo = &SetCombo;
    hooks.getAlive = &GetAlive;
    hooks.setAlive = &SetAlive;
    hooks.getShield = &GetShield;
    hooks.setShield = &SetShield;
    hooks.getBonus = &GetBonus;
    hooks.setBonus = &SetBonus;
    hooks.applyActionVariant = &ApplyActionVariant;
    hooks.applyActionPtr = &ApplyActionPtr;
    hooks.computeRatingVariant = &ComputeRatingVariant;
    hooks.computeRatingPtr = &ComputeRatingPtr;

    Result<TypeID> regType = RegisterWire07Schema(m_impl->classDb, allocator, hooks, {});
    if (regType.IsErr()) {
        CopyError(regType.GetError(), outDiag);
        Shutdown();
        return Result<void>::Failure(regType.GetError());
    }
    m_impl->hudTypeId = regType.Value();

    // Verify generated das_bindings.hpp matches ClassDB 1-for-1 (including exactTypeGuid, tombstones, method signatures).
    if (!AuditGeneratedTableAgainstClassDb(m_impl->classDb, m_impl->hudTypeId, m_impl->allPropertiesMatched,
                                           m_impl->allMethodsMatched, m_impl->allEnumsMatched, &outDiag)) {
        const Error err{ErrorCode::IncompatibleContent, StringView("WIRE07.Host"),
                        StringView("generated das_bindings.hpp diverged from ClassDB"), 0};
        if (outDiag.code == ErrorCode::Ok) {
            CopyError(err, outDiag);
        }
        Shutdown();
        return Result<void>::Failure(err);
    }

    // Resolve method IDs using names from generated das_bindings.hpp!
    Result<StringName> applyName = m_impl->classDb.InternName(StringView(gen::kPlayerHudStateApplyAction.name));
    Result<StringName> rateName = m_impl->classDb.InternName(StringView(gen::kPlayerHudStateComputeRating.name));
    if (applyName.IsErr() || rateName.IsErr()) {
        const Error err{ErrorCode::OutOfMemory, StringView("WIRE07.Host"), StringView("method name intern failed"), 0};
        CopyError(err, outDiag);
        Shutdown();
        return Result<void>::Failure(err);
    }
    m_impl->applyActionName = applyName.Value();
    m_impl->computeRatingName = rateName.Value();

    const VariantType applyArgs[] = {VariantType::Int64, VariantType::Int64};
    Result<MethodID> applyId =
        m_impl->classDb.ResolveMethod(m_impl->hudTypeId, m_impl->applyActionName, Span<const VariantType>(applyArgs, 2u));
    const VariantType rateArgs[] = {VariantType::Int64};
    Result<MethodID> rateId =
        m_impl->classDb.ResolveMethod(m_impl->hudTypeId, m_impl->computeRatingName, Span<const VariantType>(rateArgs, 1u));
    if (applyId.IsErr() || rateId.IsErr()) {
        const Error err{ErrorCode::NotFound, StringView("WIRE07.Host"),
                        StringView("failed to resolve generated methods"), 0};
        CopyError(err, outDiag);
        Shutdown();
        return Result<void>::Failure(err);
    }
    m_impl->applyActionMethodId = applyId.Value();
    m_impl->computeRatingMethodId = rateId.Value();

    Result<String> schemaJson = m_impl->classDb.ExportApiSchemaJson();
    Result<uint64_t> schemaHash = m_impl->classDb.ComputeSchemaHash();
    if (schemaJson.IsErr() || schemaHash.IsErr() || schemaJson.Value().View().Size() > UINT32_MAX) {
        const Error err{ErrorCode::InternalError, StringView("WIRE07.Host"), StringView("schema export failed"), 0};
        CopyError(err, outDiag);
        Shutdown();
        return Result<void>::Failure(err);
    }
    m_impl->schemaBytes = static_cast<uint32_t>(schemaJson.Value().View().Size());
    m_impl->schemaHash = schemaHash.Value();

    // Build daScript source by prepending the generated field-ID & enum prologue from das_bindings.hpp!
    String assembledDas(allocator);
    if (!BuildGeneratedDasSource(assembledDas, logicBodySource, m_impl->prologueBytes)) {
        const Error err{ErrorCode::OutOfMemory, StringView("WIRE07.Host"),
                        StringView("failed to build generated .das"), 0};
        CopyError(err, outDiag);
        Shutdown();
        return Result<void>::Failure(err);
    }

    reload::ReloadDiagnostic diag{};
    const reload::DaScriptSource initialSources[] = {
        {Wire07BindingHostImpl::kHudProgramId, gen::kTypes[0].type_guid, StringView("res://wire07_hud.das"),
         assembledDas.View()},
    };
    reload::DaScriptReloadFactory factory(allocator, m_impl->session,
                                          Span<const reload::DaScriptSource>(initialSources, 1u));
    if (const Result<void> regProg = factory.Register(Wire07BindingHostImpl::kHudProgramId, diag); regProg.IsErr()) {
        CopyReloadDiag(diag, outDiag);
        Shutdown();
        return regProg;
    }

    Result<reload::InstanceHandle> inst =
        m_impl->session.CreateInstance(Wire07BindingHostImpl::kHudProgramId, &diag);
    if (inst.IsErr()) {
        CopyReloadDiag(diag, outDiag);
        Shutdown();
        return Result<void>::Failure(inst.GetError());
    }
    m_impl->instance = inst.Value();

    Result<uint64_t> sub = m_impl->session.ConnectCallback(Wire07BindingHostImpl::kHudActionEventId, m_impl->instance,
                                                           reload::kDaScriptClick, &diag);
    if (sub.IsErr()) {
        CopyReloadDiag(diag, outDiag);
        Shutdown();
        return Result<void>::Failure(sub.GetError());
    }

    uint64_t liveGen = 0u;
    if (!RegisterLiveHandle(&m_impl->cHandle, m_impl, liveGen)) {
        const Error err{ErrorCode::OutOfCapacity, StringView("WIRE07.Host"),
                        StringView("live handle registry capacity exhausted"), 0};
        CopyError(err, outDiag);
        Shutdown();
        return Result<void>::Failure(err);
    }
    m_impl->generation = liveGen;
    m_impl->cHandle.impl = m_impl;
    m_impl->cHandle.generation = liveGen;
    m_impl->initialized = true;
    return Result<void>::Success();
}

Wire07TableAudit Wire07BindingHost::GetTableAudit() const noexcept {
    Wire07TableAudit audit{};
    if (!IsHostReady(m_impl)) {
        return audit;
    }
    audit.schemaHash = m_impl->schemaHash;
    audit.schemaBytes = m_impl->schemaBytes;
    audit.generatedTypeCount = gen::kTypeCount;
    audit.generatedPropertyCount = gen::kTypeCount > 0u ? gen::kTypes[0].property_count : 0u;
    audit.generatedMethodCount = gen::kTypeCount > 0u ? gen::kTypes[0].method_count : 0u;
    audit.generatedEnumCount = gen::kEnumCount;
    audit.prologueBytes = m_impl->prologueBytes;
    audit.allPropertiesMatchedClassDb = m_impl->allPropertiesMatched;
    audit.allMethodsMatchedClassDb = m_impl->allMethodsMatched;
    audit.allEnumsMatchedClassDb = m_impl->allEnumsMatched;
    return audit;
}

NovaPlayerHudState* Wire07BindingHost::CAbiHandle() noexcept {
    return IsHostReady(m_impl) ? &m_impl->cHandle : nullptr;
}

const NovaPlayerHudState* Wire07BindingHost::CAbiHandle() const noexcept {
    return IsHostReady(m_impl) ? &m_impl->cHandle : nullptr;
}

Result<int64_t> Wire07BindingHost::ReadInt64ByFieldId(uint64_t stableFieldId) const noexcept {
    if (!IsHostReady(m_impl)) {
        return Result<int64_t>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Host"), StringView("not initialized"), 0});
    }
    if (stableFieldId == 0u) {
        return Result<int64_t>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Host"), StringView("zero stableFieldId"), 0});
    }
    const PropertyInfo* prop = m_impl->classDb.FindProperty(m_impl->hudTypeId, stableFieldId);
    if (prop == nullptr || prop->getter == nullptr) {
        return Result<int64_t>::Failure(
            Error{ErrorCode::NotFound, StringView("WIRE07.Host"), StringView("unknown stableFieldId"), 0});
    }
    Result<Variant> val = prop->getter(m_impl);
    if (val.IsErr()) {
        return Result<int64_t>::Failure(val.GetError());
    }
    int64_t out = 0;
    if (!val.Value().TryGetInt64(out)) {
        return Result<int64_t>::Failure(
            Error{ErrorCode::IncompatibleContent, StringView("WIRE07.Host"), StringView("not Int64"), 0});
    }
    return Result<int64_t>::Success(out);
}

Result<bool> Wire07BindingHost::ReadBoolByFieldId(uint64_t stableFieldId) const noexcept {
    if (!IsHostReady(m_impl)) {
        return Result<bool>::Failure(
            Error{ErrorCode::InvalidState, StringView("WIRE07.Host"), StringView("not initialized"), 0});
    }
    if (stableFieldId == 0u) {
        return Result<bool>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("WIRE07.Host"), StringView("zero stableFieldId"), 0});
    }
    const PropertyInfo* prop = m_impl->classDb.FindProperty(m_impl->hudTypeId, stableFieldId);
    if (prop == nullptr || prop->getter == nullptr) {
        return Result<bool>::Failure(
            Error{ErrorCode::NotFound, StringView("WIRE07.Host"), StringView("unknown stableFieldId"), 0});
    }
    Result<Variant> val = prop->getter(m_impl);
    if (val.IsErr()) {
        return Result<bool>::Failure(val.GetError());
    }
    bool out = false;
    if (!val.Value().TryGetBool(out)) {
        return Result<bool>::Failure(
            Error{ErrorCode::IncompatibleContent, StringView("WIRE07.Host"), StringView("not Bool"), 0});
    }
    return Result<bool>::Success(out);
}

Result<int64_t> Wire07BindingHost::InvokeApplyAction(int64_t modeRaw, int64_t delta, bool usePtrCall,
                                                     Wire07Diag& outDiag) noexcept {
    outDiag = Wire07Diag{};
    if (!IsHostReady(m_impl)) {
        const Error err{ErrorCode::InvalidState, StringView("WIRE07.Host"), StringView("not initialized"), 0};
        CopyError(err, outDiag);
        return Result<int64_t>::Failure(err);
    }
    reload::ClearDiagnostic(m_impl->lastDiag);

    if (usePtrCall) {
        const MethodInfo* method = m_impl->classDb.FindMethod(m_impl->hudTypeId, m_impl->applyActionMethodId);
        if (method == nullptr) {
            const Error err{ErrorCode::NotFound, StringView("WIRE07.Host"), StringView("missing ApplyAction"), 0};
            CopyError(err, outDiag);
            return Result<int64_t>::Failure(err);
        }
        int64_t outScore = -1;
        const PtrArgSlot slots[2] = {
            {&modeRaw, sizeof(int64_t), alignof(int64_t), VariantType::Int64},
            {&delta, sizeof(int64_t), alignof(int64_t), VariantType::Int64},
        };
        const PtrReturnSlot retSlot{&outScore, sizeof(int64_t), alignof(int64_t)};
        const Result<void> invoked = InvokePtrCall(*method, m_impl, Span<const PtrArgSlot>(slots, 2u), retSlot);
        if (invoked.IsErr()) {
            CopyError(invoked.GetError(), outDiag);
            return Result<int64_t>::Failure(invoked.GetError());
        }
        if (m_impl->lastDiag.error.code != ErrorCode::Ok) {
            CopyReloadDiag(m_impl->lastDiag, outDiag);
            return Result<int64_t>::Failure(m_impl->lastDiag.error);
        }
        return Result<int64_t>::Success(outScore);
    }

    const Variant args[2] = {Variant::FromInt64(modeRaw), Variant::FromInt64(delta)};
    Result<Variant> res = CallVariantByName(m_impl->classDb, m_impl->hudTypeId, m_impl->applyActionName, m_impl,
                                            Span<const Variant>(args, 2u));
    if (res.IsErr()) {
        if (m_impl->lastDiag.error.code != ErrorCode::Ok) {
            CopyReloadDiag(m_impl->lastDiag, outDiag);
        } else {
            CopyError(res.GetError(), outDiag);
        }
        return Result<int64_t>::Failure(res.GetError());
    }
    int64_t outScore = 0;
    if (!res.Value().TryGetInt64(outScore)) {
        const Error err{ErrorCode::IncompatibleContent, StringView("WIRE07.Host"), StringView("non-Int64 return"), 0};
        CopyError(err, outDiag);
        return Result<int64_t>::Failure(err);
    }
    return Result<int64_t>::Success(outScore);
}

Result<int64_t> Wire07BindingHost::InvokeComputeRating(int64_t weight, bool usePtrCall, bool useDefaultArg,
                                                       Wire07Diag& outDiag) noexcept {
    outDiag = Wire07Diag{};
    if (!IsHostReady(m_impl)) {
        const Error err{ErrorCode::InvalidState, StringView("WIRE07.Host"), StringView("not initialized"), 0};
        CopyError(err, outDiag);
        return Result<int64_t>::Failure(err);
    }
    reload::ClearDiagnostic(m_impl->lastDiag);

    if (usePtrCall && !useDefaultArg) {
        const MethodInfo* method = m_impl->classDb.FindMethod(m_impl->hudTypeId, m_impl->computeRatingMethodId);
        if (method == nullptr) {
            const Error err{ErrorCode::NotFound, StringView("WIRE07.Host"), StringView("missing ComputeRating"), 0};
            CopyError(err, outDiag);
            return Result<int64_t>::Failure(err);
        }
        int64_t outRating = 0;
        const PtrArgSlot slot{&weight, sizeof(int64_t), alignof(int64_t), VariantType::Int64};
        const PtrReturnSlot retSlot{&outRating, sizeof(int64_t), alignof(int64_t)};
        const Result<void> invoked = InvokePtrCall(*method, m_impl, Span<const PtrArgSlot>(&slot, 1u), retSlot);
        if (invoked.IsErr()) {
            CopyError(invoked.GetError(), outDiag);
            return Result<int64_t>::Failure(invoked.GetError());
        }
        if (m_impl->lastDiag.error.code != ErrorCode::Ok) {
            CopyReloadDiag(m_impl->lastDiag, outDiag);
            return Result<int64_t>::Failure(m_impl->lastDiag.error);
        }
        return Result<int64_t>::Success(outRating);
    }

    const Variant arg = Variant::FromInt64(weight);
    const Span<const Variant> span = useDefaultArg ? Span<const Variant>() : Span<const Variant>(&arg, 1u);
    Result<Variant> res =
        CallVariantByName(m_impl->classDb, m_impl->hudTypeId, m_impl->computeRatingName, m_impl, span);
    if (res.IsErr()) {
        CopyError(res.GetError(), outDiag);
        return Result<int64_t>::Failure(res.GetError());
    }
    int64_t outRating = 0;
    if (!res.Value().TryGetInt64(outRating)) {
        const Error err{ErrorCode::IncompatibleContent, StringView("WIRE07.Host"), StringView("non-Int64 return"), 0};
        CopyError(err, outDiag);
        return Result<int64_t>::Failure(err);
    }
    return Result<int64_t>::Success(outRating);
}

Result<Wire07CompatProbeResult> Wire07BindingHost::ProbeSchemaCompatibilityRejections(
    StringView droppedHpScriptBody, Wire07Diag& outDiag) noexcept {
    outDiag = Wire07Diag{};
    if (!IsHostReady(m_impl)) {
        const Error err{ErrorCode::InvalidState, StringView("WIRE07.Host"), StringView("not initialized"), 0};
        CopyError(err, outDiag);
        return Result<Wire07CompatProbeResult>::Failure(err);
    }
    if (!droppedHpScriptBody.IsEmpty() &&
        (droppedHpScriptBody.Data() == nullptr || HasEmbeddedNul(droppedHpScriptBody))) {
        const Error err{ErrorCode::InvalidArgument, StringView("WIRE07.Compat"),
                        StringView("invalid droppedHpScriptBody"), 0};
        CopyError(err, outDiag);
        return Result<Wire07CompatProbeResult>::Failure(err);
    }
    Wire07CompatProbeResult out{};

    // 1. Delete required persisted field hp (1002) -> ClassDB::CheckCompatibilityWith must reject!
    {
        ClassDB cand(m_impl->allocator);
        Wire07SchemaOptions opt{};
        opt.dropRequiredHp = true;
        if (RegisterWire07Schema(cand, m_impl->allocator, {}, opt).IsErr()) {
            return Result<Wire07CompatProbeResult>::Failure(
                Error{ErrorCode::InternalError, StringView("WIRE07.Compat"), StringView("cand dropHp failed"), 0});
        }
        const Result<void> compat = cand.CheckCompatibilityWith(m_impl->classDb);
        out.dropRequiredHpRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent;
        out.dropRequiredHpError = compat.IsErr() ? compat.Code() : ErrorCode::Ok;
        if (compat.IsErr()) {
            CopyStringViewBounded(out.dropRequiredHpMessage, sizeof(out.dropRequiredHpMessage),
                                  compat.GetError().message);
        }
    }

    // 2. Delete required persisted field score (1001).
    {
        ClassDB cand(m_impl->allocator);
        Wire07SchemaOptions opt{};
        opt.dropRequiredScore = true;
        if (RegisterWire07Schema(cand, m_impl->allocator, {}, opt).IsOk()) {
            const Result<void> compat = cand.CheckCompatibilityWith(m_impl->classDb);
            out.dropRequiredScoreRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent;
        }
    }

    // 3. Strip Save flag from persisted field hp (1002).
    {
        ClassDB cand(m_impl->allocator);
        Wire07SchemaOptions opt{};
        opt.dropSaveFlagOnHp = true;
        if (RegisterWire07Schema(cand, m_impl->allocator, {}, opt).IsOk()) {
            const Result<void> compat = cand.CheckCompatibilityWith(m_impl->classDb);
            out.dropSaveFlagRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent;
        }
    }

    // 4. Retype hp (1002) from Int64 to Bool.
    {
        ClassDB cand(m_impl->allocator);
        Wire07SchemaOptions opt{};
        opt.retypeHpToBool = true;
        if (RegisterWire07Schema(cand, m_impl->allocator, {}, opt).IsOk()) {
            const Result<void> compat = cand.CheckCompatibilityWith(m_impl->classDb);
            out.retypeHpRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent;
        }
    }

    // 4b. Same-width exactTypeGuid retype (i32 -> u32) on score (1001) while keeping VariantType::Int64.
    {
        ClassDB cand(m_impl->allocator);
        Wire07SchemaOptions opt{};
        opt.retypeScoreI32ToU32 = true;
        if (RegisterWire07Schema(cand, m_impl->allocator, {}, opt).IsOk()) {
            CompatibilityIssue issue{};
            const Result<void> compat = cand.CheckCompatibilityDetailed(m_impl->classDb, issue);
            out.retypeScoreI32ToU32Rejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent &&
                                              issue.kind == CompatibilityIssue::Kind::PropertyTypeChanged &&
                                              issue.stableFieldId == kFieldIdScore;
            if (out.retypeScoreI32ToU32Rejected) {
                out.firstMismatchFieldId = issue.stableFieldId;
            }
        }
    }

    // 4c. Tombstone reuse (1099) and tombstone drop rejected pre-activation.
    {
        ClassDB candReuse(m_impl->allocator);
        Wire07SchemaOptions optReuse{};
        optReuse.dropTombstone = true;
        optReuse.reuseTombstoneId = true;
        if (RegisterWire07Schema(candReuse, m_impl->allocator, {}, optReuse).IsOk()) {
            CompatibilityIssue issue{};
            const Result<void> compat = candReuse.CheckCompatibilityDetailed(m_impl->classDb, issue);
            out.reuseTombstoneRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent &&
                                         issue.kind == CompatibilityIssue::Kind::TombstoneReused &&
                                         issue.stableFieldId == kFieldIdLegacyTombstone;
        }

        ClassDB candDrop(m_impl->allocator);
        Wire07SchemaOptions optDrop{};
        optDrop.dropTombstone = true;
        if (RegisterWire07Schema(candDrop, m_impl->allocator, {}, optDrop).IsOk()) {
            CompatibilityIssue issue{};
            const Result<void> compat = candDrop.CheckCompatibilityDetailed(m_impl->classDb, issue);
            out.dropTombstoneRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent &&
                                        issue.kind == CompatibilityIssue::Kind::TombstoneDropped &&
                                        issue.stableFieldId == kFieldIdLegacyTombstone;
        }
    }

    // 4d. Method signature change (ApplyAction delta Int64 -> Float64) rejected both by ClassDB compat and
    //     pre-activation stale-header audit against compiled das_bindings.hpp.
    {
        ClassDB candSig(m_impl->allocator);
        Wire07SchemaOptions optSig{};
        optSig.breakApplyActionSignature = true;
        Result<TypeID> regSig = RegisterWire07Schema(candSig, m_impl->allocator, {}, optSig);
        if (regSig.IsOk()) {
            CompatibilityIssue issue{};
            const Result<void> compat = candSig.CheckCompatibilityDetailed(m_impl->classDb, issue);
            out.breakMethodSigRejected = compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent &&
                                         issue.kind == CompatibilityIssue::Kind::MethodIncompatible &&
                                         issue.memberName == StringView("ApplyAction");

            bool pOk = false;
            bool mOk = false;
            bool eOk = false;
            Wire07Diag staleDiag{};
            const bool auditOk = AuditGeneratedTableAgainstClassDb(candSig, regSig.Value(), pOk, mOk, eOk, &staleDiag);
            out.staleHeaderMismatchRejected = !auditOk && pOk && !mOk && staleDiag.code == ErrorCode::IncompatibleContent;
            if (staleDiag.detail[0] != '\0') {
                CopyCStringBounded(out.staleHeaderMismatchDetail, sizeof(out.staleHeaderMismatchDetail),
                                   staleDiag.detail, sizeof(staleDiag.detail));
            }
        }
    }

    // 4e. Registration-time rejection for duplicate property name, zero stableFieldId, and Transient+Save conflict.
    {
        ClassDB candDup(m_impl->allocator);
        Wire07SchemaOptions optDup{};
        optDup.duplicatePropertyName = true;
        const bool dupRej = RegisterWire07Schema(candDup, m_impl->allocator, {}, optDup).Code() == ErrorCode::AlreadyExists;

        ClassDB candZero(m_impl->allocator);
        Wire07SchemaOptions optZero{};
        optZero.zeroFieldId = true;
        const bool zeroRej = RegisterWire07Schema(candZero, m_impl->allocator, {}, optZero).Code() == ErrorCode::InvalidArgument;

        ClassDB candTs(m_impl->allocator);
        Wire07SchemaOptions optTs{};
        optTs.transientSaveConflict = true;
        const bool tsRej = RegisterWire07Schema(candTs, m_impl->allocator, {}, optTs).Code() == ErrorCode::InvalidArgument;

        out.duplicateNameRegisterRejected = dupRej && zeroRej && tsRej;
    }

    // 4f. Type layout mismatch (size/alignment drift) rejected pre-activation against compiled das_bindings.hpp.
    {
        ClassDB candLayout(m_impl->allocator);
        Wire07SchemaOptions optLayout{};
        optLayout.corruptTypeLayout = true;
        Result<TypeID> regLayout = RegisterWire07Schema(candLayout, m_impl->allocator, {}, optLayout);
        if (regLayout.IsOk()) {
            bool pOk = false;
            bool mOk = false;
            bool eOk = false;
            Wire07Diag layoutDiag{};
            const bool auditOk =
                AuditGeneratedTableAgainstClassDb(candLayout, regLayout.Value(), pOk, mOk, eOk, &layoutDiag);
            out.layoutMismatchRejected =
                !auditOk && layoutDiag.code == ErrorCode::IncompatibleContent &&
                strstr(layoutDiag.detail, "layout") != nullptr;
        }
    }

    // 5. Try to prepare a real daScript candidate whose schema omits required Save field hp (1002),
    // enforcing a pre-commit compatibility gate against the generated stable field table (das_bindings.hpp).
    if (!droppedHpScriptBody.IsEmpty()) {
        String assembled(m_impl->allocator);
        uint32_t prologueLen = 0u;
        if (BuildGeneratedDasSource(assembled, droppedHpScriptBody, prologueLen)) {
            reload::ReloadDiagnostic diag{};
            const reload::DaScriptSource candSrc[] = {
                {Wire07BindingHostImpl::kHudProgramId, gen::kTypes[0].type_guid,
                 StringView("res://wire07_dropped_hp.das"), assembled.View()},
            };
            reload::DaScriptReloadFactory rawFactory(m_impl->allocator, m_impl->session,
                                                     Span<const reload::DaScriptSource>(candSrc, 1u));
            struct CompatGatedFactory {
                reload::ProgramFactory inner{};
                uint64_t missingFieldId = 0u;
                bool rejectedMissingRequired = false;

                static Result<Unique<reload::IReloadProgram>> Prepare(void* ctx, reload::ProgramId pid,
                                                                      uint64_t version,
                                                                      reload::ReloadDiagnostic& d) noexcept {
                    auto* self = static_cast<CompatGatedFactory*>(ctx);
                    if (self == nullptr || self->inner.prepare == nullptr) {
                        reload::SetDiagnostic(d, ErrorCode::InvalidState, reload::ReloadPhase::Prepare,
                                              StringView("null compat-gated factory"), pid, 0u, 0u);
                        return Result<Unique<reload::IReloadProgram>>::Failure(d.error);
                    }
                    Result<Unique<reload::IReloadProgram>> prog =
                        self->inner.prepare(self->inner.context, pid, version, d);
                    if (prog.IsErr()) {
                        return prog;
                    }
                    if (prog.Value().Get() == nullptr) {
                        reload::SetDiagnostic(d, ErrorCode::InternalError, reload::ReloadPhase::Prepare,
                                              StringView("prepared null program"), pid, 0u, 0u);
                        return Result<Unique<reload::IReloadProgram>>::Failure(d.error);
                    }
                    const reload::StateSchema& candSchema = prog.Value()->Schema();
                    const gen::TypeBinding& gType = gen::kTypes[0];
                    if (gType.property_count > 0u && gType.properties == nullptr) {
                        reload::SetDiagnostic(d, ErrorCode::InternalError, reload::ReloadPhase::Prepare,
                                              StringView("null generated property table"), pid, 0u, 0u);
                        return Result<Unique<reload::IReloadProgram>>::Failure(d.error);
                    }
                    constexpr uint32_t kSaveFlagBit = 1u << 5;
                    for (uint32_t i = 0u; i < gType.property_count; ++i) {
                        const gen::PropertyBinding& prop = gType.properties[i];
                        if ((prop.flags & kSaveFlagBit) != 0u && candSchema.Find(prop.stable_field_id) == nullptr) {
                            self->missingFieldId = prop.stable_field_id;
                            self->rejectedMissingRequired = true;
                            reload::SetDiagnostic(d, ErrorCode::IncompatibleContent, reload::ReloadPhase::Prepare,
                                                  "candidate script dropped required Save stableFieldId", pid, 0u,
                                                  prop.stable_field_id);
                            return Result<Unique<reload::IReloadProgram>>::Failure(d.error);
                        }
                    }
                    return prog;
                }
            } gated{rawFactory.Factory(), 0u, false};

            const reload::ProgramId pid = Wire07BindingHostImpl::kHudProgramId;
            const reload::ProgramFactory gatedFactory{&gated, &CompatGatedFactory::Prepare};
            const Result<void> prepared =
                m_impl->session.PreparePrograms(Span<const reload::ProgramId>(&pid, 1u), gatedFactory, &diag);
            const reload::StateSchema* active = m_impl->session.ActiveSchema(pid);
            out.droppedScriptCandidateRejected =
                prepared.IsErr() && prepared.Code() == ErrorCode::IncompatibleContent &&
                gated.rejectedMissingRequired && gated.missingFieldId == gen::PlayerHudStateFieldIds::kHp &&
                active != nullptr && active->Find(gen::PlayerHudStateFieldIds::kHp) != nullptr &&
                m_impl->session.PreparedProgramCount() == 0u &&
                m_impl->session.ProgramVersion(pid) == 1u;
            if (prepared.IsErr()) {
                CopyReloadDiag(diag, outDiag);
            }
        }
    }

    return Result<Wire07CompatProbeResult>::Success(out);
}

uint64_t Wire07BindingHost::ActiveProgramVersion() const noexcept {
    return IsHostReady(m_impl) ? m_impl->session.ProgramVersion(Wire07BindingHostImpl::kHudProgramId) : 0u;
}

uint32_t Wire07BindingHost::ActiveFieldCount() const noexcept {
    if (!IsHostReady(m_impl)) {
        return 0u;
    }
    const reload::StateInstance* st = m_impl->session.InstanceState(m_impl->instance);
    return st != nullptr ? static_cast<uint32_t>(st->FieldCount()) : 0u;
}

} // namespace nova::wire07

// ---- Generated C99 ABI implementations (exact declarations from generated engine_c_api.h) ----
extern "C" {

int32_t nova_player_hud_state_get_score(const NovaPlayerHudState* self, int64_t* out_value) {
    const nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_value == nullptr) return -1;
    const nova::Result<nova::Variant> r = nova::wire07::GetScore(impl);
    int64_t tmp = 0;
    if (r.IsErr() || !r.Value().TryGetInt64(tmp)) return -2;
    *out_value = tmp;
    return 0;
}

int32_t nova_player_hud_state_set_score(NovaPlayerHudState* self, int64_t value) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr) return -1;
    return nova::wire07::SetScore(impl, nova::Variant::FromInt64(value)).IsOk() ? 0 : -2;
}

int32_t nova_player_hud_state_get_hp(const NovaPlayerHudState* self, int64_t* out_value) {
    const nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_value == nullptr) return -1;
    const nova::Result<nova::Variant> r = nova::wire07::GetHp(impl);
    int64_t tmp = 0;
    if (r.IsErr() || !r.Value().TryGetInt64(tmp)) return -2;
    *out_value = tmp;
    return 0;
}

int32_t nova_player_hud_state_set_hp(NovaPlayerHudState* self, int64_t value) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr) return -1;
    return nova::wire07::SetHp(impl, nova::Variant::FromInt64(value)).IsOk() ? 0 : -2;
}

int32_t nova_player_hud_state_get_combo(const NovaPlayerHudState* self, int64_t* out_value) {
    const nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_value == nullptr) return -1;
    const nova::Result<nova::Variant> r = nova::wire07::GetCombo(impl);
    int64_t tmp = 0;
    if (r.IsErr() || !r.Value().TryGetInt64(tmp)) return -2;
    *out_value = tmp;
    return 0;
}

int32_t nova_player_hud_state_set_combo(NovaPlayerHudState* self, int64_t value) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr) return -1;
    return nova::wire07::SetCombo(impl, nova::Variant::FromInt64(value)).IsOk() ? 0 : -2;
}

int32_t nova_player_hud_state_get_alive(const NovaPlayerHudState* self, uint8_t* out_value) {
    const nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_value == nullptr) return -1;
    const nova::Result<nova::Variant> r = nova::wire07::GetAlive(impl);
    bool b = false;
    if (r.IsErr() || !r.Value().TryGetBool(b)) return -2;
    *out_value = b ? 1u : 0u;
    return 0;
}

int32_t nova_player_hud_state_set_alive(NovaPlayerHudState* self, uint8_t value) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr) return -1;
    return nova::wire07::SetAlive(impl, nova::Variant::FromBool(value != 0u)).IsOk() ? 0 : -2;
}

int32_t nova_player_hud_state_get_shield(const NovaPlayerHudState* self, uint8_t* out_value) {
    const nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_value == nullptr) return -1;
    const nova::Result<nova::Variant> r = nova::wire07::GetShield(impl);
    bool b = false;
    if (r.IsErr() || !r.Value().TryGetBool(b)) return -2;
    *out_value = b ? 1u : 0u;
    return 0;
}

int32_t nova_player_hud_state_set_shield(NovaPlayerHudState* self, uint8_t value) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr) return -1;
    return nova::wire07::SetShield(impl, nova::Variant::FromBool(value != 0u)).IsOk() ? 0 : -2;
}

int32_t nova_player_hud_state_get_bonus(const NovaPlayerHudState* self, int64_t* out_value) {
    const nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_value == nullptr) return -1;
    const nova::Result<nova::Variant> r = nova::wire07::GetBonus(impl);
    int64_t tmp = 0;
    if (r.IsErr() || !r.Value().TryGetInt64(tmp)) return -2;
    *out_value = tmp;
    return 0;
}

int32_t nova_player_hud_state_set_bonus(NovaPlayerHudState* self, int64_t value) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr) return -1;
    return nova::wire07::SetBonus(impl, nova::Variant::FromInt64(value)).IsOk() ? 0 : -2;
}

int32_t nova_player_hud_state_apply_action(NovaPlayerHudState* self, int64_t mode, int64_t delta,
                                           int64_t* out_result) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_result == nullptr) return -1;
    nova::reload::ClearDiagnostic(impl->lastDiag);
    const nova::Variant args[2] = {nova::Variant::FromInt64(mode), nova::Variant::FromInt64(delta)};
    const nova::Result<nova::Variant> res = nova::CallVariantByName(
        impl->classDb, impl->hudTypeId, impl->applyActionName, impl,
        nova::Span<const nova::Variant>(args, 2u));
    if (res.IsErr()) {
        const int32_t errCode = static_cast<int32_t>(res.Code());
        return errCode > 0 ? -errCode : -2;
    }
    int64_t tmp = 0;
    if (!res.Value().TryGetInt64(tmp)) {
        return -3;
    }
    *out_result = tmp;
    return 0;
}

int32_t nova_player_hud_state_compute_rating(NovaPlayerHudState* self, int64_t weight, int64_t* out_result) {
    nova::wire07::Wire07BindingHostImpl* impl = nova::wire07::ResolveLiveHost(self);
    if (impl == nullptr || out_result == nullptr) return -1;
    const nova::MethodInfo* method = impl->classDb.FindMethod(impl->hudTypeId, impl->computeRatingMethodId);
    if (method == nullptr) return -2;
    nova::reload::ClearDiagnostic(impl->lastDiag);
    int64_t tmp = 0;
    const nova::PtrArgSlot slot{&weight, sizeof(int64_t), alignof(int64_t), nova::VariantType::Int64};
    const nova::PtrReturnSlot ret{&tmp, sizeof(int64_t), alignof(int64_t)};
    const nova::Result<void> invoked =
        nova::InvokePtrCall(*method, impl, nova::Span<const nova::PtrArgSlot>(&slot, 1u), ret);
    if (invoked.IsErr()) {
        const int32_t errCode = static_cast<int32_t>(invoked.Code());
        return errCode > 0 ? -errCode : -2;
    }
    if (impl->lastDiag.error.code != nova::ErrorCode::Ok) {
        const int32_t errCode = static_cast<int32_t>(impl->lastDiag.error.code);
        return errCode > 0 ? -errCode : -2;
    }
    *out_result = tmp;
    return 0;
}

} // extern "C"
