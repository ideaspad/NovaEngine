// CPU regression for the history transaction. The fixture supplies a resident
// texture and prepared packets, without opening a window or a graphics device.
#include "graphics_internal.hpp"
#include "store.hpp"

#include <stdio.h>

namespace {
namespace r = nova::resources;
namespace g = nova::graphics;
using nova::Status;
constexpr r::Key kImage{9, 0, 0, r::Kind::Texture};

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "history.cpp(%d) %s\n", __LINE__, #__VA_ARGS__);                                          \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

bool Used(g::Display& display, r::Batch batch, uint64_t expected) noexcept {
    nova::FrameToken result{display.runtime, UINT64_MAX};
    const auto before = result;
    const Status status = g::First(display, batch, kImage, result);
    if (!expected) {
        return status == Status::Unavailable && result == before;
    }
    return status == Status::Ok && result == nova::FrameToken{display.runtime, expected};
}

g::detail::Quad Owner(r::Batch batch) noexcept {
    g::detail::Quad quad{};
    quad.key = kImage;
    quad.batch = batch;
    return quad;
}

bool Run(nova::RuntimeToken token) noexcept {
    r::ServiceConfig service{};
    service.limits.readers = 8;
    r::Store store(token, service);
    CHECK(r::detail::Prepare(store).status == Status::Ok);
    const auto alloc = store.heap.Context();
    store.active = nova::MakeUnique<r::detail::Catalog>(alloc, alloc);
    CHECK(store.active);
    auto& catalog = *store.active;
    catalog.directory.info.version = {token, {}, 1, 1};
    CHECK(catalog.directory.entries.Reserve(1) && catalog.directory.entries.TryPushBack({kImage.guid, kImage.type}));
    CHECK(catalog.blocks.Reserve(1) && catalog.blocks.TryEmplaceBack() && catalog.blocks[0].data.Allocate(alloc, 44));
    store.enabled = true;

    g::Config config{};
    config.limits.identities = 6;
    g::Display display(store, config);
    config.display = &display;
    display.runtime = token;
    nova::Array<uint32_t> evictions(alloc);
    g::detail::Packet packet(alloc);
    packet.mount = catalog.directory.info;
    CHECK(packet.quads.Reserve(4));
    r::Batch batch[6]{};
    for (auto& item : batch) {
        CHECK(r::Track(store, {kImage}, item).status == Status::Ok);
    }
    auto component = Owner({});
    component.component = {{{token, 1, 0, 1}, 0, 1}, 2, 0, 1};
    component.field = 3;
    // The earliest retired owner sorts last by batch serial.
    packet.frame = {token, 1};
    CHECK(packet.quads.TryPushBack(Owner(batch[3])) && packet.quads.TryPushBack(component) &&
          packet.quads.TryPushBack(Owner(batch[0])));
    CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Ok);
    g::detail::CommitUses(display, evictions);
    packet.frame.frameId = 2;
    packet.quads.Clear();
    CHECK(packet.quads.TryPushBack(Owner(batch[2])) && packet.quads.TryPushBack(Owner(batch[1])));
    CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Ok);
    g::detail::CommitUses(display, evictions);
    CHECK(display.uses.Size() == 6);

    packet.frame.frameId = 3;
    packet.quads[0] = Owner(batch[5]);
    packet.quads[1] = Owner(batch[4]);
    CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Capacity);
    const auto early = batch[3];
    const auto later = batch[1];
    const auto tied = batch[2];
    CHECK(r::Untrack(store, batch[3]).status == Status::Ok);
    CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Capacity);
    CHECK(evictions.IsEmpty() && display.additions.IsEmpty() && Used(display, early, 1));
    CHECK(r::Untrack(store, batch[1]).status == Status::Ok && r::Untrack(store, batch[2]).status == Status::Ok);
    CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Ok);
    CHECK(evictions.Size() == 2);
    // Abandon a prepared submission. A retry sees the entire original history.
    {
        r::detail::Guard guard(store);
        CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Reentrant);
    }
    CHECK(Used(display, early, 1) && Used(display, later, 2) && Used(display, tied, 2) && Used(display, batch[4], 0));
    CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Ok && evictions.Size() == 2);
    g::detail::CommitUses(display, evictions);
    CHECK(Used(display, early, 0) && Used(display, later, 0) && Used(display, tied, 2));
    CHECK(Used(display, batch[4], 3) && Used(display, batch[5], 3));

    r::Batch previous = tied;
    for (uint64_t id = 4; id < 10004; ++id) {
        r::Batch next{};
        CHECK(r::Track(store, {kImage}, next).status == Status::Ok);
        packet.frame.frameId = id;
        packet.quads[0] = packet.quads[1] = Owner(next);
        CHECK(g::detail::PrepareUses(display, packet, evictions) == Status::Ok && evictions.Size() == 1);
        CHECK(Used(display, next, 0) && Used(display, previous, id == 4 ? 2 : id - 1));
        g::detail::CommitUses(display, evictions);
        CHECK(display.uses.Size() == 6 && Used(display, previous, 0) && Used(display, next, id));
        previous = next;
        CHECK(r::Untrack(store, next).status == Status::Ok && Used(display, previous, id));
    }
    nova::FrameToken result{};
    CHECK(g::First(display, kImage, result) == Status::Ok && result.frameId == 1);
    CHECK(g::First(display, component.component, component.field, kImage, result) == Status::Ok && result.frameId == 1);
    CHECK(Used(display, batch[0], 1) && Used(display, batch[4], 3) && Used(display, batch[5], 3));
    for (auto& item : batch) {
        if (item.serial) {
            CHECK(r::Untrack(store, item).status == Status::Ok);
        }
    }
    CHECK(!store.stats.readers);
    return true;
}
} // namespace

int main() {
    nova::RuntimeToken token{};
    const nova::RuntimeConfig config{};
    if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) != Status::Ok ||
        nova::Start(token) != Status::Ok || !Run(token) || nova::RequestStop(token) != Status::Ok ||
        nova::Pump(token) != Status::Ok || nova::Release(token) != Status::Ok) {
        return 1;
    }
    puts("PASS first-use history: identities=6 churn=10000 readers=0");
    return 0;
}
