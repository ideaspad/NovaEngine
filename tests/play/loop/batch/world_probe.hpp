#pragma once

#include "packet.hpp"

#include <nova/world.hpp>

namespace replay {
namespace w = nova::world;
using nova::Status;

// The application owns sprite identity. World owns all transform evaluation.
// A snapshot may return entities in a different order from the draw list.
struct Actor {
    w::EntityRef ref{};
    Attributes attributes{};
};

struct NativeScene {
    w::ServiceConfig config{};
    bool owns = false;
    nova::RuntimeToken runtime{};
    w::WorldRef world{};
    Actor pool[kCapacity]{};
    uint32_t capacity = 0;

    static Status Lifecycle(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
        auto& scene = *static_cast<NativeScene*>(context);
        return w::WorldService(&scene.config, token, stage, scene.owns);
    }

    bool Open(uint32_t count) noexcept {
        const nova::RuntimeConfig options{this, Lifecycle};
        if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(options), &options, runtime) != Status::Ok ||
            nova::Start(runtime) != Status::Ok || !owns || !config.store ||
            w::OpenWorld(*config.store, world).status != Status::Ok) {
            return false;
        }
        w::Edit edit{};
        if (w::Begin(*config.store, world, edit).status != Status::Ok) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            w::Draft draft{};
            if (w::StageEntity(*config.store, edit, {}, draft).status != Status::Ok) {
                static_cast<void>(w::Discard(*config.store, edit));
                return false;
            }
        }
        w::Published created[kCapacity]{};
        if (w::Commit(*config.store, edit, created, count, capacity).status != Status::Ok || capacity != count) {
            static_cast<void>(w::Discard(*config.store, edit));
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            pool[i].ref = created[i].entity;
        }
        return true;
    }

    bool Evaluate(const uint32_t* input, uint32_t* result, uint32_t& active) noexcept {
        w::Store& store = *config.store;
        w::Edit edit{};
        const uint32_t count = input[0];
        if (count > capacity || w::Begin(store, world, edit).status != Status::Ok) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const Row row = Decode(input + 1 + i * kRowWords);
            const w::Matrix local{row.m00, row.m01, row.x, row.m10, row.m11, row.y};
            if (w::StageTransform(store, edit, {pool[i].ref}, local).status != Status::Ok) {
                static_cast<void>(w::Discard(store, edit));
                return false;
            }
            pool[i].attributes = row.attributes;
        }
        uint32_t created = 0;
        if (w::Commit(store, edit, nullptr, 0, created).status != Status::Ok || created) {
            static_cast<void>(w::Discard(store, edit));
            return false;
        }
        w::Snapshot snapshot{};
        if (w::Capture(store, world, snapshot).status != Status::Ok) {
            return false;
        }
        w::SnapshotView view{};
        bool ok = w::ReadSnapshot(store, snapshot, view).status == Status::Ok && view.info.entities == capacity &&
                  view.entities && !view.info.components;
        for (uint32_t i = 0; ok && i < count; ++i) {
            uint32_t j = i;
            if (view.entities[j].ref != pool[i].ref) {
                for (j = 0; j < capacity && view.entities[j].ref != pool[i].ref; ++j) {
                }
            }
            if (j == capacity) {
                ok = false;
                break;
            }
            const auto& m = view.entities[j].world;
            Encode(result + 1 + active * kRowWords, {m.m00, m.m01, m.m02, m.m10, m.m11, m.m12, pool[i].attributes});
            ++active;
        }
        result[0] = active;
        return w::ReleaseSnapshot(store, snapshot).status == Status::Ok && ok && active == count;
    }

    bool Close() noexcept {
        bool ok = !world.generation || w::CloseWorld(*config.store, world).status == Status::Ok;
        if (!runtime.generation) {
            return ok;
        }
        Status status = nova::RequestStop(runtime);
        for (uint32_t i = 0; i < 64 && (status == Status::Pending || status == Status::Ok); ++i) {
            nova::RuntimeInfo info{};
            if (nova::QueryRuntime(runtime, info) != Status::Ok) {
                return false;
            }
            if (info.state == nova::RuntimeState::Stopped) {
                return nova::Release(runtime) == Status::Ok && !config.store && !owns && ok;
            }
            status = nova::Pump(runtime);
        }
        return false;
    }
};
} // namespace replay
