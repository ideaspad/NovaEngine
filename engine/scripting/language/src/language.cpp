#include "detail.hpp"

// The generated layout selects the matching implementation even for hosts
// compiling these sources directly, outside the NovaLanguage CMake target.
#if defined(NOVA_LANG_HALO_VERSION)
#include <nova/halo.hpp>
#endif

#include <atomic>

namespace nova::language {
namespace {

struct Binding {
    RuntimeToken runtime{};
    uint64_t registration = 0;
    uint64_t activeFrame = 0;
    uint64_t lastFrame = 0;
    HostHooks hooks{};
#if defined(NOVA_LANG_HALO_VERSION)
    const halo::Api* api = nullptr;
    halo::Context* context = nullptr;
#endif
    bool closing = false;
};

// Only a successful owner-thread QueryRuntime permits access to the slot.
// Worker threads use the separate value-only path in requests.cpp.
constinit Binding bindings[kRuntimeCapacity];

uint64_t ReserveRegistration() noexcept {
    static constinit std::atomic<uint64_t> next{1};
    uint64_t value = next.load(std::memory_order_relaxed);
    while (value && !next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) {
    }
    return value;
}

uint32_t Lookup(const NovaLangScope& scope, Binding*& binding, RuntimeInfo& info) noexcept {
    const Status status = QueryRuntime({scope.id, scope.generation}, info);
    if (status != Status::Ok) {
        return FromRuntime(status);
    }
    Binding& current = bindings[scope.id - 1];
    if (!scope.registration || scope.registration != current.registration || current.runtime != info.token) {
        return NOVA_LANG_STALE;
    }
    binding = &current;
    return NOVA_LANG_OK;
}

uint32_t Phase(const NovaLangScope& scope, const Binding& binding, const RuntimeInfo& info) noexcept {
    if (scope.frameId && scope.frameId != binding.activeFrame) {
        return NOVA_LANG_STALE;
    }
    if (binding.closing || info.stopRequested) {
        return NOVA_LANG_NOT_READY;
    }
    const RuntimeState required = scope.frameId ? RuntimeState::InFrame : RuntimeState::Ready;
    return info.state == required && scope.frameId == binding.activeFrame ? NOVA_LANG_OK : NOVA_LANG_NOT_READY;
}

uint32_t Resolve(const NovaLangScope* scope, Binding*& binding, bool destroying = false) noexcept {
    if (!scope) {
        return NOVA_LANG_INVALID;
    }
    RuntimeInfo info{};
    const uint32_t status = Lookup(*scope, binding, info);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (destroying && !scope->frameId && !binding->activeFrame && binding->closing &&
        !detail::IsInCallback(info.token)) {
        return NOVA_LANG_OK;
    }
    return Phase(*scope, *binding, info);
}

#if defined(NOVA_LANG_HALO_VERSION)
constexpr halo::Contract kExpectedHalo{
    NOVA_LANG_HALO_VERSION, NOVA_LANG_HALO_SIGNATURE, NOVA_LANG_HALO_DIGEST_BYTES
};

uint32_t HaloStatus(halo::Status status) noexcept {
    switch (status) {
    case halo::Status::Ok: return NOVA_LANG_OK;
    case halo::Status::Invalid: return NOVA_LANG_INVALID;
    case halo::Status::Stale: return NOVA_LANG_STALE;
    case halo::Status::Conflict: return NOVA_LANG_CONFLICT;
    case halo::Status::Capacity: return NOVA_LANG_CAPACITY;
    case halo::Status::Denied: return NOVA_LANG_DENIED;
    case halo::Status::Incompatible: return NOVA_LANG_INCOMPATIBLE;
    case halo::Status::Failed: return NOVA_LANG_FAILED;
    case halo::Status::Pending: return NOVA_LANG_PENDING;
    case halo::Status::Unsupported: return NOVA_LANG_UNSUPPORTED;
    case halo::Status::Unavailable: return NOVA_LANG_UNAVAILABLE;
    case halo::Status::Cancelled: return NOVA_LANG_CANCELLED;
    }
    return NOVA_LANG_FAILED;
}

uint32_t Fail(NovaLangHaloResult* result, uint32_t status) noexcept {
    if (!result) {
        return NOVA_LANG_INVALID;
    }
    *result = {status, 0, 0};
    return status;
}

uint32_t Report(NovaLangHaloResult& out, halo::Result result) noexcept {
    out = {HaloStatus(result.status), static_cast<uint32_t>(result.mismatch), result.field};
    return out.status;
}

halo::Token NativeToken(const NovaLangHaloToken& token) noexcept {
    return {token.owner, token.slot, token.generation};
}

template <class A, class B>
bool Overlap(const A* a, const B* b) noexcept {
    const uintptr_t first = reinterpret_cast<uintptr_t>(a);
    const uintptr_t second = reinterpret_cast<uintptr_t>(b);
    return first <= second ? second - first < sizeof(A) : first - second < sizeof(B);
}

uint32_t NOVA_LANG_CALL CreateHalo(const NovaLangScope* scope, const NovaLangHaloDefinition* definition,
                                   NovaLangHaloToken* token, NovaLangHaloResult* out) noexcept {
    if (!out || !definition || !token || !scope || Overlap(token, definition) || Overlap(token, scope)) {
        return Fail(out, NOVA_LANG_INVALID);
    }
    Binding* binding = nullptr;
    const uint32_t status = Resolve(scope, binding);
    if (status != NOVA_LANG_OK) {
        return Fail(out, status);
    }
    const halo::Definition source{{definition->textureGuid, definition->localId, definition->hasLocalId},
                                   definition->opacity};
    halo::Token created = NativeToken(*token);
    const halo::Result result = binding->api->create(*binding->context, source, created);
    if (result.status == halo::Status::Ok) {
        *token = {created.owner, created.slot, created.generation};
    }
    return Report(*out, result);
}

uint32_t NOVA_LANG_CALL SetOpacity(const NovaLangScope* scope, const NovaLangHaloToken* token,
                                   float opacity, NovaLangHaloResult* out) noexcept {
    if (!out || !token) {
        return Fail(out, NOVA_LANG_INVALID);
    }
    Binding* binding = nullptr;
    const uint32_t status = Resolve(scope, binding);
    if (status != NOVA_LANG_OK) {
        return Fail(out, status);
    }
    return Report(*out, binding->api->setOpacity(*binding->context, NativeToken(*token), opacity));
}

uint32_t NOVA_LANG_CALL CommitHalo(const NovaLangScope* scope, const NovaLangHaloToken* token,
                                   NovaLangHaloResult* out) noexcept {
    if (!out || !token) {
        return Fail(out, NOVA_LANG_INVALID);
    }
    Binding* binding = nullptr;
    const uint32_t status = Resolve(scope, binding);
    if (status != NOVA_LANG_OK) {
        return Fail(out, status);
    }
    return Report(*out, binding->api->commit(*binding->context, NativeToken(*token)));
}

uint32_t NOVA_LANG_CALL ReadHalo(const NovaLangScope* scope, const NovaLangHaloToken* token,
                                 NovaLangHaloDefinition* value, NovaLangHaloResult* out) noexcept {
    if (!out || !token || !value || !scope || Overlap(value, token) || Overlap(value, scope)) {
        return Fail(out, NOVA_LANG_INVALID);
    }
    Binding* binding = nullptr;
    const uint32_t status = Resolve(scope, binding);
    if (status != NOVA_LANG_OK) {
        return Fail(out, status);
    }
    halo::Definition native{};
    const halo::Result result = binding->api->read(*binding->context, NativeToken(*token), native);
    if (result.status == halo::Status::Ok) {
        *value = {native.texture.guid, native.texture.localId, native.texture.hasLocalId, native.opacity};
    }
    return Report(*out, result);
}

uint32_t NOVA_LANG_CALL DestroyHalo(const NovaLangScope* scope, const NovaLangHaloToken* token,
                                    NovaLangHaloResult* out) noexcept {
    if (!out || !token) {
        return Fail(out, NOVA_LANG_INVALID);
    }
    Binding* binding = nullptr;
    const uint32_t status = Resolve(scope, binding, true);
    if (status != NOVA_LANG_OK) {
        return Fail(out, status);
    }
    return Report(*out, binding->api->destroy(*binding->context, NativeToken(*token)));
}
#endif

constexpr NovaLangApi kApi{
    NOVA_LANG_VERSION, sizeof(NovaLangApi), detail::Batch, detail::CopyUtf8,
#if defined(NOVA_LANG_HALO_VERSION)
    CreateHalo, SetOpacity, CommitHalo, ReadHalo, DestroyHalo,
#endif
    detail::Begin, detail::Cancel, detail::Post, detail::Stop
};

} // namespace

uint32_t FromRuntime(Status code) noexcept {
    switch (code) {
    case Status::Ok: return NOVA_LANG_OK;
    case Status::Pending: return NOVA_LANG_PENDING;
    case Status::Unsupported: return NOVA_LANG_UNSUPPORTED;
    case Status::Unavailable: return NOVA_LANG_UNAVAILABLE;
    case Status::Invalid: return NOVA_LANG_INVALID;
    case Status::Stale: return NOVA_LANG_STALE;
    case Status::Capacity: return NOVA_LANG_CAPACITY;
    case Status::Conflict: return NOVA_LANG_CONFLICT;
    case Status::Cancelled: return NOVA_LANG_CANCELLED;
    case Status::Failed: return NOVA_LANG_FAILED;
    case Status::Incompatible: return NOVA_LANG_INCOMPATIBLE;
    case Status::WrongThread: return NOVA_LANG_WRONG_THREAD;
    case Status::Reentrant: return NOVA_LANG_REENTRANT;
    }
    return NOVA_LANG_FAILED;
}

Status ToRuntime(uint32_t code) noexcept {
    switch (code) {
    case NOVA_LANG_OK: return Status::Ok;
    case NOVA_LANG_PENDING: return Status::Pending;
    case NOVA_LANG_UNSUPPORTED: return Status::Unsupported;
    case NOVA_LANG_UNAVAILABLE: return Status::Unavailable;
    case NOVA_LANG_INVALID:
    case NOVA_LANG_INVALID_UTF8:
    case NOVA_LANG_OVERFLOW: return Status::Invalid;
    case NOVA_LANG_STALE: return Status::Stale;
    case NOVA_LANG_CAPACITY: return Status::Capacity;
    case NOVA_LANG_CONFLICT: return Status::Conflict;
    case NOVA_LANG_CANCELLED: return Status::Cancelled;
    case NOVA_LANG_INCOMPATIBLE: return Status::Incompatible;
    case NOVA_LANG_WRONG_THREAD: return Status::WrongThread;
    case NOVA_LANG_REENTRANT: return Status::Reentrant;
    default: return Status::Failed;
    }
}

uint32_t Attach(RuntimeToken runtime, const NovaLangApi* api, const HostHooks& hooks, NovaLangScope& out) noexcept {
    if (api != &kApi) {
        return NOVA_LANG_INCOMPATIBLE;
    }
    if (out.id || out.generation || out.registration || out.frameId) {
        return NOVA_LANG_CONFLICT;
    }
    if ((hooks.deliver == nullptr) != (hooks.settle == nullptr)) {
        return NOVA_LANG_INVALID;
    }
    RuntimeInfo info{};
    const Status status = QueryRuntime(runtime, info);
    if (status != Status::Ok) {
        return FromRuntime(status);
    }
    if (info.state != RuntimeState::Ready || info.stopRequested) {
        return NOVA_LANG_NOT_READY;
    }
    Binding& binding = bindings[runtime.id - 1];
    if (binding.registration) {
        return NOVA_LANG_CONFLICT;
    }
#if defined(NOVA_LANG_HALO_VERSION)
    const halo::Api* haloApi = nullptr;
    const halo::Result bound = halo::Bind(kExpectedHalo, haloApi);
    if (bound.status != halo::Status::Ok) {
        return HaloStatus(bound.status);
    }
#endif
    const uint64_t registration = ReserveRegistration();
    if (!registration) {
        return NOVA_LANG_CAPACITY;
    }
#if defined(NOVA_LANG_HALO_VERSION)
    halo::Context* context = nullptr;
    const halo::Result opened = haloApi->open(context);
    if (opened.status != halo::Status::Ok) {
        return HaloStatus(opened.status);
    }
    binding = {runtime, registration, 0, 0, hooks, haloApi, context, false};
#else
    binding = {runtime, registration, 0, 0, hooks, false};
#endif
    out = {runtime.id, runtime.generation, registration, 0};
    return NOVA_LANG_OK;
}

uint32_t EnterFrame(const NovaLangScope& session, const FrameView& frame, NovaLangScope& out) noexcept {
    RuntimeInfo info{};
    Binding* binding = nullptr;
    const uint32_t status = Lookup(session, binding, info);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (session.frameId || frame.token.runtime != info.token || !frame.token.frameId) {
        return NOVA_LANG_STALE;
    }
    if (binding->activeFrame || detail::IsInCallback(info.token)) {
        return NOVA_LANG_REENTRANT;
    }
    if (info.state != RuntimeState::InFrame || info.stopRequested || binding->closing) {
        return NOVA_LANG_NOT_READY;
    }
    if (frame.token.frameId <= binding->lastFrame) {
        return NOVA_LANG_STALE;
    }
    if (out.id || out.generation || out.registration || out.frameId) {
        return NOVA_LANG_CONFLICT;
    }
    binding->lastFrame = frame.token.frameId;
    binding->activeFrame = frame.token.frameId;
    out = session;
    out.frameId = frame.token.frameId;
    return NOVA_LANG_OK;
}

uint32_t LeaveFrame(const NovaLangScope& frame) noexcept {
    RuntimeInfo info{};
    Binding* binding = nullptr;
    const uint32_t status = Lookup(frame, binding, info);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (!frame.frameId || frame.frameId != binding->activeFrame || info.state != RuntimeState::InFrame) {
        return NOVA_LANG_STALE;
    }
    if (detail::IsInCallback(info.token)) {
        return NOVA_LANG_REENTRANT;
    }
    binding->activeFrame = 0;
    return NOVA_LANG_OK;
}

uint32_t Quiesce(const NovaLangScope& session) noexcept {
    RuntimeInfo info{};
    Binding* binding = nullptr;
    const uint32_t status = Lookup(session, binding, info);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (session.frameId) {
        return NOVA_LANG_STALE;
    }
    binding->closing = true;
    const uint32_t drained = detail::Drain(session);
    if (drained != NOVA_LANG_OK) {
        return drained;
    }
    return binding->activeFrame ? NOVA_LANG_PENDING : NOVA_LANG_OK;
}

uint32_t Detach(NovaLangScope& session) noexcept {
    const uint32_t drained = Quiesce(session);
    if (drained != NOVA_LANG_OK) {
        return drained;
    }
    Binding& binding = bindings[session.id - 1];
#if defined(NOVA_LANG_HALO_VERSION)
    const halo::Result closed = binding.api->close(binding.context);
    if (closed.status != halo::Status::Ok) {
        return HaloStatus(closed.status);
    }
#endif
    binding = {};
    session = {};
    return NOVA_LANG_OK;
}

namespace detail {

uint32_t ResolveTransport(const NovaLangScope* scope, uint32_t id, uint32_t generation, HostHooks& out) noexcept {
    if (!scope) {
        return NOVA_LANG_INVALID;
    }
    if (scope->id != id || scope->generation != generation) {
        return NOVA_LANG_STALE;
    }
    Binding* binding = nullptr;
    const uint32_t status = Resolve(scope, binding);
    if (status == NOVA_LANG_OK) {
        out = binding->hooks;
    }
    return status;
}

uint32_t ResolveRequestOwner(const NovaLangScope& scope, bool allowClosing, HostHooks& hooks) noexcept {
    RuntimeInfo info{};
    Binding* binding = nullptr;
    const uint32_t status = Lookup(scope, binding, info);
    if (status != NOVA_LANG_OK) {
        return status;
    }
    if (scope.frameId && scope.frameId != binding->activeFrame) {
        return NOVA_LANG_STALE;
    }
    if (!allowClosing) {
        if (binding->closing || info.stopRequested) {
            return NOVA_LANG_CANCELLED;
        }
        if (IsInCallback(info.token) && !IsDelivering(info.token)) {
            return NOVA_LANG_REENTRANT;
        }
        if (!IsDelivering(info.token)) {
            const uint32_t phase = Phase(scope, *binding, info);
            if (phase != NOVA_LANG_OK) {
                return phase;
            }
        }
    }
    hooks = binding->hooks;
    return NOVA_LANG_OK;
}

uint32_t NOVA_LANG_CALL Stop(const NovaLangScope* scope) noexcept {
    if (!scope) {
        return NOVA_LANG_INVALID;
    }
    HostHooks hooks{};
    const uint32_t status = ResolveRequestOwner(*scope, false, hooks);
    return status == NOVA_LANG_OK ? FromRuntime(RequestStop({scope->id, scope->generation})) : status;
}

} // namespace detail
} // namespace nova::language

extern "C" uint32_t NOVA_LANG_CALL NovaLangBind(const uint32_t* words, uint32_t count,
                                                const NovaLangApi** outApi, uint32_t* badWord) {
    using namespace nova;
    using namespace nova::language;
    if (outApi) {
        *outApi = nullptr;
    }
    if (badWord) {
        *badWord = UINT32_MAX;
    }
    if (!outApi || !badWord || !words) {
        return NOVA_LANG_INVALID;
    }
    if (count != NOVA_LANG_WORD_COUNT || RuntimeVersion() != NOVA_LANG_RUNTIME_VERSION) {
        return NOVA_LANG_INCOMPATIBLE;
    }
    uint32_t expected[NOVA_LANG_WORD_COUNT]{};
    NovaLangLayout(expected, NOVA_LANG_WORD_COUNT);
    for (uint32_t i = 0; i < count; ++i) {
        if (words[i] != expected[i]) {
            *badWord = i;
            return NOVA_LANG_INCOMPATIBLE;
        }
    }
#if defined(NOVA_LANG_HALO_VERSION)
    const halo::Api* native = nullptr;
    const halo::Result result = halo::Bind(kExpectedHalo, native);
    if (result.status != halo::Status::Ok || !native || !native->open || !native->close || !native->create ||
        !native->setOpacity || !native->commit || !native->read || !native->destroy) {
        return NOVA_LANG_INCOMPATIBLE;
    }
#endif
    *outApi = &kApi;
    return NOVA_LANG_OK;
}
