#pragma once

#include "project.hpp"

#include <nova/world.hpp>

namespace nova::app {

// One map per application. A sprite's painter index can change every frame.
// Retain only entity identities, never device leases or borrowed World views.
// The owning WorldService closes the store on cancellation.
struct WorldObjects {
    struct Entry {
        uint32_t id = 0;
        world::EntityRef entity{};
    };
    world::WorldRef world{};
    uint32_t count = 0;
    Entry live[project::kMaxSprites]{};

    // Keep the largest commit buffers off small browser and mobile stacks.
    Entry next[project::kMaxSprites]{};
    world::Published created[project::kMaxSprites]{};
};

// Called during Play after validating the input commands. One World edit
// covers all removals, creates and transforms, even on a complete scene swap.
[[nodiscard]] inline Status SyncWorldObjects(world::Store& store, WorldObjects& objects,
                                             project::FrameOutput& output) noexcept {
    if (output.count > project::kMaxSprites) {
        return Status::Capacity;
    }
    uint32_t indices[project::kMaxSprites]{};
    bool retained[project::kMaxSprites]{};
    uint32_t count = 0;
    for (uint32_t i = 0; i < output.count; ++i) {
        const uint32_t id = output.sprites[i].objectId;
        if (!id) {
            continue;
        }
        for (uint32_t j = 0; j < count; ++j) {
            if (objects.next[j].id == id) {
                return Status::Conflict;
            }
        }
        auto& entry = objects.next[count];
        entry = {id, {}};
        for (uint32_t j = 0; j < objects.count; ++j) {
            if (objects.live[j].id == id) {
                retained[j] = true;
                entry.entity = objects.live[j].entity;
                break;
            }
        }
        indices[count++] = i;
    }
    if (!count && !objects.count) {
        return Status::Ok;
    }
    // Opening is part of the first edit. Keep that World private until the
    // edit commits so a rejected first frame cannot publish an empty World.
    world::WorldRef target = objects.world;
    const bool first = !target.generation;
    if (first) {
        const auto opened = world::OpenWorld(store, target);
        if (opened.status != Status::Ok) {
            return opened.status;
        }
    }
    world::Edit edit{};
    Status status = world::Begin(store, target, edit).status;
    for (uint32_t i = 0; i < objects.count && status == Status::Ok; ++i) {
        if (!retained[i]) {
            status = world::StageRemove(store, edit, objects.live[i].entity).status;
        }
    }
    for (uint32_t i = 0; i < count && status == Status::Ok; ++i) {
        const auto& sprite = output.sprites[indices[i]];
        const world::Matrix local{sprite.m00, sprite.m01, sprite.x, sprite.m10, sprite.m11, sprite.y};
        const auto& entry = objects.next[i];
        if (entry.entity.generation) {
            status = world::StageTransform(store, edit, {entry.entity}, local).status;
        } else {
            world::EntityDesc desc{};
            desc.local = local;
            desc.origin.node = entry.id;
            world::Draft draft{};
            status = world::StageEntity(store, edit, desc, draft).status;
        }
    }
    uint32_t required = 0;
    if (status == Status::Ok) {
        status = world::Commit(store, edit, objects.created, project::kMaxSprites, required).status;
    }
    if (status != Status::Ok) {
        // Closing a newly opened World also drops its private edit. Never
        // discard another caller's edit when Begin on a live World failed.
        if (first) {
            const auto closed = world::CloseWorld(store, target);
            return closed.status == Status::Ok ? status : closed.status;
        }
        if (edit.serial) {
            const auto discarded = world::Discard(store, edit);
            return discarded.status == Status::Ok ? status : discarded.status;
        }
        return status;
    }

    // Only entity creates emit Published rows, in draft order. Publish the
    // complete identity map before borrowing the committed world matrices.
    objects.world = target;
    uint32_t created = 0;
    for (uint32_t i = 0; i < count; ++i) {
        auto& entry = objects.live[i];
        entry = objects.next[i];
        if (!entry.entity.generation) {
            entry.entity = objects.created[created++].entity;
        }
    }
    objects.count = count;
    for (uint32_t i = 0; i < count; ++i) {
        world::EntityView view{};
        const auto read = world::ReadEntity(store, objects.live[i].entity, view);
        if (read.status != Status::Ok) {
            return read.status;
        }
        auto& sprite = output.sprites[indices[i]];
        sprite.m00 = view.world.m00;
        sprite.m01 = view.world.m01;
        sprite.x = view.world.m02;
        sprite.m10 = view.world.m10;
        sprite.m11 = view.world.m11;
        sprite.y = view.world.m12;
    }
    return Status::Ok;
}

} // namespace nova::app
