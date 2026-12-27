#include "world_internal.hpp"

#include <atomic>
#include <new>

namespace nova::world {

namespace {

uint64_t NextIdentity() noexcept {
    static std::atomic<uint64_t> next{0};
    uint64_t previous = next.load(std::memory_order_relaxed);
    while (previous != UINT64_MAX) {
        if (next.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed)) {
            return previous + 1;
        }
    }
    return 0;
}

Status StartService(ServiceConfig& config, RuntimeToken runtime, bool& owns) noexcept {
    if (config.store) {
        return Status::Conflict;
    }
    const Resources& r = config.resources;
    const bool any = r.current || r.acquire || r.retain || r.read || r.check || r.release;
    const bool complete = r.current && r.acquire && r.retain && r.read && r.check && r.release;
    if ((any && !complete) || (config.typeCount && !config.types)) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < config.typeCount; ++i) {
        const TypeOps& ops = config.types[i];
        if (!ops.type || !ops.prepare || !ops.read || !ops.retire) {
            return Status::Invalid;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (config.types[j].type == ops.type) {
                return Status::Conflict;
            }
        }
    }
    const uint64_t id = NextIdentity();
    if (!id) {
        return Status::Capacity;
    }
    Store* store = new (std::nothrow) Store(runtime, id, r);
    if (!store || !detail::Copy(store->types, config.types, config.typeCount)) {
        delete store;
        return Status::Capacity;
    }
    config.store = store;
    owns = true;
    return Status::Ok;
}

void CancelWorlds(Store& store) noexcept {
    store.stopping = true;
    if (!store.busy) {
        detail::Guard guard(store);
        store.worlds.Reset();
    }
}

} // namespace

Status WorldService(void* context, RuntimeToken runtime, Stage stage, bool& owns) noexcept {
    if (!context) {
        return Status::Invalid;
    }
    RuntimeInfo info{};
    Status result = QueryRuntime(runtime, info);
    if (result != Status::Ok) {
        return result;
    }
    auto& config = *static_cast<ServiceConfig*>(context);
    if (stage == Stage::Start) {
        return info.state == RuntimeState::Starting ? StartService(config, runtime, owns) : Status::Conflict;
    }
    // The service graph cancels every entered service, even one that failed
    // before acquiring its Store. A reused config may belong to another token.
    if (!owns) {
        return stage == Stage::Cancel || stage == Stage::Drain ? Status::Ok : Status::Conflict;
    }
    if (!config.store || config.store->runtime != runtime) {
        return Status::Stale;
    }
    if (info.state != RuntimeState::Stopping) {
        return Status::Conflict;
    }
    Store& store = *config.store;
    switch (stage) {
        case Stage::Cancel:
            CancelWorlds(store);
            return Status::Ok;
        case Stage::Drain:
            CancelWorlds(store);
            return store.busy || !store.images.IsEmpty() ? Status::Pending : Status::Ok;
        case Stage::Cleanup:
            if (store.busy || !store.worlds.IsEmpty() || !store.images.IsEmpty()) {
                return Status::Conflict;
            }
            delete config.store;
            config.store = nullptr;
            owns = false;
            return Status::Ok;
        default:
            return Status::Invalid;
    }
}

} // namespace nova::world
