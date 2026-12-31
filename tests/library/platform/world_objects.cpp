// LBWORLD-01: drive the same sprite-to-World bridge as the platform shell.
#include "world_objects.hpp"

#include <limits>
#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
namespace w = world;

#define REQUIRE(condition)                                                            \
    do {                                                                              \
        if (!(condition)) {                                                           \
            fprintf(stderr, "world_objects.cpp:%d failed: %s\n", __LINE__, #condition); \
            exit(1);                                                                  \
        }                                                                             \
    } while (false)

struct Host {
    w::ServiceConfig service{};
    bool owns = false;
    RuntimeToken runtime{};
    app::WorldObjects objects{};
    project::FrameOutput output{};
    uint64_t time = 0;

    static Status Service(void* context, RuntimeToken runtime, Stage stage) noexcept {
        auto& host = *static_cast<Host*>(context);
        return w::WorldService(&host.service, runtime, stage, host.owns);
    }

    static Status Play(void* context, const FrameView&) noexcept {
        auto& host = *static_cast<Host*>(context);
        return app::SyncWorldObjects(*host.service.store, host.objects, host.output);
    }

    void StartHost() noexcept {
        const RuntimeConfig config{this, Service};
        REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
        REQUIRE(Start(runtime) == Status::Ok && owns && service.store);
    }

    void Frame() noexcept {
        FrameReport report{};
        time += 16000000;
        REQUIRE(RunHeadlessFrame(runtime, {time}, {this, Play}, report) == Status::Ok);
        REQUIRE(report.entered && report.closed);
    }

    void StopHost() noexcept {
        REQUIRE(RequestStop(runtime) == Status::Ok);
        REQUIRE(Pump(runtime) == Status::Ok && !owns && !service.store);
        REQUIRE(Release(runtime) == Status::Ok);
    }
};

void Exercise(Host& host) noexcept {
    auto& store = *host.service.store;
    auto& objects = host.objects;
    auto& output = host.output;
    auto& a = output.sprites[0];
    auto& b = output.sprites[1];
    auto& c = output.sprites[2];
    output.count = 3;
    b.x = 27;
    host.Frame();
    REQUIRE(!objects.world.generation && b.x == 27);

    // The first persistent frame must not leave even an empty World behind
    // when a valid create is followed by a rejected create.
    a.objectId = 1;
    c.objectId = 2;
    c.y = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Invalid);
    REQUIRE(objects.world == w::WorldRef{} && !objects.count);

    a.objectId = UINT32_MAX;
    a.x = 5;
    c.objectId = 7;
    c.y = 11;
    host.Frame();
    REQUIRE(objects.count == 2 && objects.live[0].id == UINT32_MAX && objects.live[1].id == 7);
    const auto first = objects.live[0].entity;
    const auto second = objects.live[1].entity;
    w::EntityView view{};
    REQUIRE(w::ReadEntity(store, first, view).status == Status::Ok);
    REQUIRE(view.origin.node == UINT32_MAX && view.local.m02 == 5);

    // The original painter order reverses. Point the second at the first so
    // echoing the incoming local matrix instead of reading World will fail.
    w::Edit edit{};
    uint32_t required = 0;
    REQUIRE(w::Begin(store, objects.world, edit).status == Status::Ok);
    REQUIRE(w::StageParent(store, edit, {second}, {first}, w::ParentMode::KeepLocal).status == Status::Ok);
    REQUIRE(w::Commit(store, edit, nullptr, 0, required).status == Status::Ok);
    a.objectId = 7;
    a.x = 4;
    a.y = 9;
    a.texture = 3;
    a.tag = 938;
    a.rgba = 0x808080ff;
    c.objectId = UINT32_MAX;
    c.m00 = 0;
    c.m01 = -2;
    c.m10 = 3;
    c.m11 = 0;
    c.x = 100;
    c.y = 200;
    host.Frame();
    REQUIRE(objects.live[0].entity == second && objects.live[1].entity == first);
    REQUIRE(a.x == 82 && a.y == 212 && a.m00 == 0 && a.m01 == -2 && a.m10 == 3 && a.m11 == 0);
    REQUIRE(b.x == 27 && a.texture == 3 && a.tag == 938 && a.rgba == 0x808080ff);
    REQUIRE(w::ReadEntity(store, second, view).status == Status::Ok);
    REQUIRE(view.local.m02 == 4 && view.world.m02 == 82 && view.parent == first);

    // Reject a duplicate, overflow and busy edit without touching live rows.
    w::WorldInfo before{}, after{};
    REQUIRE(w::QueryWorld(store, objects.world, before).status == Status::Ok && before.entities == 2);
    c.objectId = 7;
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Conflict);
    output.count = project::kMaxSprites + 1;
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Capacity);
    output.count = 2;
    REQUIRE(w::Begin(store, objects.world, edit).status == Status::Ok);
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Conflict);
    REQUIRE(w::Discard(store, edit).status == Status::Ok);

    // A rejected transform must not publish its valid prefix.
    output.count = 3;
    c.objectId = UINT32_MAX;
    c.y = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Invalid);
    REQUIRE(w::ReadEntity(store, second, view).status == Status::Ok && view.local.m02 == 4);
    c.y = 200;

    // Stage a removal and update, then reject the final new object's matrix.
    // Both original identities must remain live until the corrected batch.
    output.count = 2;
    a.x = 90;
    b.objectId = 8;
    b.x = std::numeric_limits<float>::infinity();
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Invalid);
    REQUIRE(w::QueryWorld(store, objects.world, after).status == Status::Ok);
    REQUIRE(after.revision == before.revision && after.entities == 2 && objects.count == 2);
    REQUIRE(objects.live[0].entity == second && objects.live[1].entity == first);
    REQUIRE(w::ReadEntity(store, second, view).status == Status::Ok);
    REQUIRE(view.local.m02 == 4 && view.parent == first && view.world.m02 == 82);
    b.x = 13;
    host.Frame();
    REQUIRE(objects.count == 2 && objects.live[0].entity == second && objects.live[1].id == 8);
    REQUIRE(w::ReadEntity(store, first, view).status == Status::Stale);
    REQUIRE(w::ReadEntity(store, second, view).status == Status::Ok && !view.parent.generation && a.x == 90);
    output.count = 0;
    host.Frame();
    REQUIRE(objects.count == 0 && w::ReadEntity(store, second, view).status == Status::Stale);
    REQUIRE(w::QueryWorld(store, objects.world, after).status == Status::Ok && after.entities == 0);

    output.count = project::kMaxSprites;
    for (uint32_t i = 0; i < output.count; ++i) {
        output.sprites[i].objectId = i + 1;
    }
    host.Frame();
    REQUIRE(objects.count == output.count && objects.live[6].id == 7 && objects.live[6].entity != second);
    const auto old = objects.live[6].entity;
    w::EntityRef retired[project::kMaxSprites]{};
    for (uint32_t i = 0; i < output.count; ++i) {
        retired[i] = objects.live[i].entity;
        output.sprites[i].objectId += output.count;
    }
    host.Frame();
    REQUIRE(w::ReadEntity(store, old, view).status == Status::Stale);
    REQUIRE(w::QueryWorld(store, objects.world, after).status == Status::Ok && after.entities == output.count);
    REQUIRE(after.advances == 0);
    for (uint32_t i = 0; i < output.count; ++i) {
        REQUIRE(w::ReadEntity(store, retired[i], view).status == Status::Stale);
        REQUIRE(w::ReadEntity(store, objects.live[i].entity, view).status == Status::Ok);
        REQUIRE(view.origin.node == output.sprites[i].objectId && objects.live[i].id == view.origin.node);
    }
}

// Reordering must preserve identities even when every slot is occupied.
// The same transaction may also retire some ids and claim their old slots.
void FullTurnover(Host& host) noexcept {
    auto& store = *host.service.store;
    auto& objects = host.objects;
    auto& output = host.output;
    constexpr uint32_t size = project::kMaxSprites;
    REQUIRE(objects.count == size && output.count == size);
    app::WorldObjects::Entry previous[size]{};
    for (uint32_t i = 0; i < size; ++i) {
        previous[i] = objects.live[i];
        auto& sprite = output.sprites[i];
        sprite.objectId = objects.live[size - i - 1].id;
        sprite.x = static_cast<float>(i);
    }
    host.Frame();
    w::EntityView view{};
    for (uint32_t i = 0; i < size; ++i) {
        const auto& entry = objects.live[i];
        REQUIRE(entry.entity == previous[size - i - 1].entity && entry.id == output.sprites[i].objectId);
        REQUIRE(w::ReadEntity(store, entry.entity, view).status == Status::Ok);
        REQUIRE(view.origin.node == entry.id && view.local.m02 == static_cast<float>(i));
        if (i % 2) {
            output.sprites[i].objectId = UINT32_MAX - i;
        }
        output.sprites[i].x = static_cast<float>(size + i);
    }
    w::WorldInfo before{}, after{};
    REQUIRE(w::QueryWorld(store, objects.world, before).status == Status::Ok);
    auto& tail = output.sprites[size - 1];
    const uint32_t replacement = tail.objectId;
    tail.objectId = output.sprites[0].objectId;
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Conflict);
    tail.objectId = replacement;
    tail.y = std::numeric_limits<float>::infinity();
    REQUIRE(app::SyncWorldObjects(store, objects, output) == Status::Invalid);
    REQUIRE(w::QueryWorld(store, objects.world, after).status == Status::Ok);
    REQUIRE(before.revision == after.revision && after.entities == size && objects.count == size);
    for (uint32_t i = 0; i < size; ++i) {
        const auto& entry = previous[size - i - 1];
        REQUIRE(objects.live[i].id == entry.id && objects.live[i].entity == entry.entity);
        REQUIRE(w::ReadEntity(store, entry.entity, view).status == Status::Ok);
        REQUIRE(view.origin.node == entry.id && view.local.m02 == static_cast<float>(i));
    }
    tail.y = 0;
    host.Frame();
    REQUIRE(w::QueryWorld(store, objects.world, after).status == Status::Ok);
    REQUIRE(after.revision == before.revision + 1 && after.entities == size && objects.count == size);
    for (uint32_t i = 0; i < size; ++i) {
        const auto old = previous[size - i - 1].entity;
        const auto& entry = objects.live[i];
        REQUIRE(entry.id == output.sprites[i].objectId);
        if (i % 2) {
            REQUIRE(w::ReadEntity(store, old, view).status == Status::Stale);
        } else {
            REQUIRE(entry.entity == old);
        }
        REQUIRE(w::ReadEntity(store, entry.entity, view).status == Status::Ok);
        REQUIRE(view.origin.node == entry.id && view.world.m02 == static_cast<float>(size + i));
    }
}
} // namespace

int main() {
    Host host{};
    host.StartHost();
    Exercise(host);
    FullTurnover(host);
    host.StopHost();
    Host restarted{};
    restarted.StartHost();
    restarted.output.count = 1;
    restarted.output.sprites[0].objectId = 7;
    REQUIRE(app::SyncWorldObjects(*restarted.service.store, host.objects, restarted.output) == Status::Stale);
    restarted.Frame();
    REQUIRE(restarted.objects.count == 1 && restarted.objects.world != host.objects.world);
    restarted.StopHost();
    puts("World objects passed: identity, hierarchy, rollback, retirement, full swap, restart");
    return 0;
}
