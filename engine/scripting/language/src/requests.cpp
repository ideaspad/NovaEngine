#include "detail.hpp"

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
#include <mutex>
#endif

namespace nova::language::detail {
namespace {

// Worker posts see only the value key and accepting flag. Slots are stable
// through the single owner-thread settlement, including nested cancellation
// from a delivery callback. The extra slot covers that in-flight delivery.
struct Record {
    NovaLangRequest key{};
    NovaLangDeliverFn deliver = nullptr;
    NovaLangSettleFn settle = nullptr;
    bool accepting = false;
};

struct Requests {
    Record records[kRequestCapacity + 1]{};
    bool delivering = false;
    bool settling = false;
};

constinit Requests requests[kRuntimeCapacity];

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
std::mutex locks[kRuntimeCapacity];
#endif

class Guard {
public:
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    explicit Guard(uint32_t id) noexcept : lock_(locks[id - 1]) { lock_.lock(); }
    ~Guard() { lock_.unlock(); }
private:
    std::mutex& lock_;
#else
    explicit Guard(uint32_t) noexcept {}
#endif
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

NovaLangScope Session(const NovaLangRequest& request) noexcept {
    return {request.id, request.generation, request.registration, 0};
}

RequestToken Token(const NovaLangRequest& request) noexcept {
    return {{request.id, request.generation}, request.serial};
}

// Caller has established the runtime index. The owner can inspect keys
// without locking because only the owner writes. Worker reads hold Guard.
Record* Find(const NovaLangRequest& key) noexcept {
    for (Record& record : requests[key.id - 1].records) {
        if (record.key.registration == key.registration && Token(record.key) == Token(key)) {
            return &record;
        }
    }
    return nullptr;
}

bool Alive(void* context, RequestToken token) noexcept {
    const Record& record = *static_cast<const Record*>(context);
    HostHooks hooks{};
    return record.accepting && Token(record.key) == token &&
           ResolveRequestOwner(Session(record.key), true, hooks) == NOVA_LANG_OK;
}

Status Deliver(void* context, RequestToken token, uint64_t value) noexcept {
    if (!Alive(context, token)) {
        return Status::Stale;
    }
    const Record& record = *static_cast<const Record*>(context);
    Requests& owner = requests[token.runtime.id - 1];
    const NovaLangRequest key = record.key;
    owner.delivering = true;
    const uint32_t status = record.deliver(&key, value);
    owner.delivering = false;
    return ToRuntime(status);
}

void Settle(void* context, RequestToken token, Status status) noexcept {
    Record& record = *static_cast<Record*>(context);
    const NovaLangRequest key = record.key;
    const NovaLangSettleFn settle = record.settle;
    {
        const Guard guard(token.runtime.id);
        record = {};
    }
    Requests& owner = requests[token.runtime.id - 1];
    owner.settling = true;
    settle(&key, FromRuntime(status));
    owner.settling = false;
}

} // namespace

bool IsInCallback(RuntimeToken token) noexcept {
    const Requests& owner = requests[token.id - 1];
    return owner.delivering || owner.settling;
}

bool IsDelivering(RuntimeToken token) noexcept {
    const Requests& owner = requests[token.id - 1];
    return owner.delivering && !owner.settling;
}

uint32_t NOVA_LANG_CALL Begin(const NovaLangScope* scope, NovaLangRequest* out) noexcept {
    const uintptr_t source = reinterpret_cast<uintptr_t>(scope);
    const uintptr_t target = reinterpret_cast<uintptr_t>(out);
    if (!source || !target || source % alignof(NovaLangScope) || target % alignof(NovaLangRequest) ||
        (source <= target ? target - source < sizeof(*scope) : source - target < sizeof(*out))) {
        return NOVA_LANG_INVALID;
    }
    *out = {};
    HostHooks hooks{};
    const uint32_t resolved = ResolveRequestOwner(*scope, false, hooks);
    if (resolved != NOVA_LANG_OK) {
        return resolved;
    }
    if (!hooks.deliver || !hooks.settle) {
        return NOVA_LANG_UNSUPPORTED;
    }
    const RuntimeToken runtime{scope->id, scope->generation};
    const Guard guard(runtime.id);
    for (Record& item : requests[runtime.id - 1].records) {
        if (!item.key.serial) {
            RequestToken token{};
            const Status status = BeginRequest(runtime, {&item, Deliver, Settle, Alive}, token);
            if (status != Status::Ok) {
                return FromRuntime(status);
            }
            *out = {runtime.id, runtime.generation, token.serial, scope->registration};
            item = {*out, hooks.deliver, hooks.settle, true};
            return NOVA_LANG_OK;
        }
    }
    return NOVA_LANG_CAPACITY;
}

uint32_t NOVA_LANG_CALL Cancel(const NovaLangRequest* request) noexcept {
    if (!request) {
        return NOVA_LANG_INVALID;
    }
    const NovaLangRequest key = *request;
    HostHooks hooks{};
    const uint32_t resolved = ResolveRequestOwner(Session(key), true, hooks);
    if (resolved != NOVA_LANG_OK) {
        return resolved;
    }
    if (requests[key.id - 1].settling) {
        return NOVA_LANG_REENTRANT;
    }
    if (!key.serial || !Find(key)) {
        return NOVA_LANG_STALE;
    }
    // Cancel can settle synchronously. Never hold Guard over this call.
    return FromRuntime(CancelRequest(Token(key)));
}

uint32_t NOVA_LANG_CALL Post(const NovaLangRequest* request, uint64_t value) noexcept {
    if (!request) {
        return NOVA_LANG_INVALID;
    }
    const NovaLangRequest key = *request;
    if (!key.id || key.id > kRuntimeCapacity || !key.generation || !key.serial || !key.registration) {
        return NOVA_LANG_STALE;
    }
    const Guard guard(key.id);
    const Record* record = Find(key);
    if (!record) {
        return NOVA_LANG_STALE;
    }
    // The runtime mailbox copies only a value. Its lock is released before
    // executing any owner callback, so there is no inverse lock acquisition.
    return record->accepting ? FromRuntime(PostCompletion(Token(key), value)) : NOVA_LANG_CANCELLED;
}

uint32_t Drain(const NovaLangScope& session) noexcept {
    Requests& owner = requests[session.id - 1];
    {
        const Guard guard(session.id);
        for (Record& item : owner.records) {
            item.accepting = false;
        }
    }
    if (owner.delivering || owner.settling) {
        return NOVA_LANG_PENDING;
    }
    for (const Record& item : owner.records) {
        if (!item.key.serial) {
            continue;
        }
        const Status status = CancelRequest(Token(item.key));
        if (status == Status::Cancelled) {
            return NOVA_LANG_PENDING; // A closed mailbox settles on Pump.
        }
        if (status != Status::Ok) {
            return FromRuntime(status);
        }
    }
    return NOVA_LANG_OK;
}

} // namespace nova::language::detail
