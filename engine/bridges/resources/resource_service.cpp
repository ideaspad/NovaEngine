#include "store.hpp"

#include <new>

namespace nova::resources {
namespace {

Status StartService(ServiceConfig& config, RuntimeToken runtime, bool& owns) noexcept {
    if (config.store || owns) {
        return Status::Conflict;
    }
    Store* store = new (std::nothrow) Store(runtime, config);
    if (!store) {
        return Status::Capacity;
    }
    const Result prepared = detail::Prepare(*store);
    if (prepared.status != Status::Ok) {
        delete store;
        return prepared.status;
    }
    store->ownerConfig = &config;
    config.store = store;
    owns = true;
    return Status::Ok;
}

bool Pending(const Store& store) noexcept {
    const Stats& stats = store.stats;
    // CollectRetired unlinks old catalogs iteratively. Never destroy a chain through Store's destructor.
    return (store.textures.stop && !store.texturesDrained) || store.retired || stats.work || stats.receipts ||
           stats.readers || (store.active && detail::Holds(store, *store.active));
}

Status StopService(Store& store, Stage stage) noexcept {
    // A source callback can request stop while the owner is still in a resource operation.
    // Cancel is one-shot, so let the next drain do the cancellation in that case.
    if (store.busy) {
        return Status::Pending;
    }
    detail::Guard guard(store);
    const auto& textures = store.textures;
    if (!store.stopping) {
        store.stopping = true;
        detail::StopChanges(store);
        detail::CancelAll(store);
        if (textures.stop) {
            const Status cancel = textures.stop(textures.context, Stage::Cancel);
            if (cancel != Status::Ok && cancel != Status::Pending) {
                return cancel;
            }
        }
    }
    if (stage == Stage::Cancel) {
        return Status::Ok;
    }
    // An issued ticket must still return through RunWork, even after its final subscriber left.
    uint32_t processed = 0;
    const Result result = detail::PumpCompleted(store, UINT32_MAX, processed);
    detail::CollectRetired(store);
    if (result.status != Status::Ok) {
        return result.status;
    }
    // Device completion and the last CPU reader may arrive in either order.
    if (textures.stop && !store.texturesDrained) {
        const Status drain = textures.stop(textures.context, Stage::Drain);
        if (drain != Status::Ok) {
            return drain;
        }
        store.texturesDrained = true;
    }
    return Pending(store) ? Status::Pending : Status::Ok;
}

} // namespace

Status ResourceService(void* context, RuntimeToken runtime, Stage stage, bool& owns) noexcept {
    if (!context) {
        return Status::Invalid;
    }
    RuntimeInfo info{};
    const Status checked = QueryRuntime(runtime, info);
    if (checked != Status::Ok) {
        return checked;
    }
    auto& config = *static_cast<ServiceConfig*>(context);
    if (stage == Stage::Start) {
        return info.state == RuntimeState::Starting ? StartService(config, runtime, owns) : Status::Conflict;
    }
    // A failed start also receives Cancel and Drain. The configuration may belong to another instance.
    if (!owns) {
        return stage == Stage::Cancel || stage == Stage::Drain ? Status::Ok : Status::Conflict;
    }
    Store* store = config.store;
    if (!store || store->runtime != runtime) {
        return Status::Stale;
    }
    if (info.state != RuntimeState::Stopping) {
        return Status::Conflict;
    }
    if (stage == Stage::Cancel || stage == Stage::Drain) {
        return StopService(*store, stage);
    }
    if (stage != Stage::Cleanup) {
        return Status::Invalid;
    }
    if (store->busy || !store->stopping || Pending(*store)) {
        return Status::Conflict;
    }
    Status cleanup = Status::Ok;
    {
        detail::Guard guard(*store);
        auto& textures = store->textures;
        if (textures.stop) {
            cleanup = textures.stop(textures.context, Stage::Cleanup);
            textures = {};
        }
        // Source release can start a peer Runtime. Keep this configuration occupied until it returns.
        store->active.Reset();
    }
    config.store = nullptr;
    delete store;
    owns = false;
    return cleanup == Status::Pending ? Status::Invalid : cleanup;
}

} // namespace nova::resources
