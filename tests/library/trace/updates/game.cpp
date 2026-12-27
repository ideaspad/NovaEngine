#include "../app.hpp"

#include <string.h>

namespace sample_app {
namespace {

bool Settled(r::Phase phase) noexcept {
    return phase == r::Phase::Published || phase == r::Phase::Rejected || phase == r::Phase::Cancelled;
}

Status InspectScene(App& app) noexcept {
    Assignment sample{};
    if (!app.scenes.InspectUpdate(*app.worlds.store, sample.field, sample.states)) {
        return Status::Stale;
    }
    const auto& current = app.current.version;
    const auto& version = sample.field.before.version;
    if (version.runtime != current.runtime || version.mount != current.mount || version.device != current.device ||
        memcmp(version.revision, current.revision.bytes, sizeof(version.revision))) {
        return Status::Stale;
    }
    sample.layer = app.update.layer;
    sample.write = app.update.gate.write;
    app.update.live = sample;
    return Status::Ok;
}

// Observe the resource receipt before recording any use on the newly opened
// frame. Collection can invoke project code and runs after the frame instead.
Status InspectUpdate(App& app, bool collect) noexcept {
    Updates& update = app.update;
    const auto& ticket = update.pending.change;
    if (!ticket.serial) {
        return Status::Ok;
    }
    auto& store = *app.resources.store;
    const Status result = r::InspectChange(store, ticket, app.change).status;
    if (result != Status::Ok) {
        return result;
    }
    const auto phase = app.change.phase;
    if (phase == r::Phase::Ready || phase == r::Phase::Published) {
        update.prepared = ticket.serial;
    }
    if (phase == r::Phase::Published && !update.published) {
        if (!app.change.effective.frameId || app.change.after != app.current.version) {
            return Status::Stale;
        }
        update.published = app.change.effective.frameId;
        if (update.pending.replacement) {
            ++update.gate.write;
            update.layer = 2;
        }
    } else if (phase == r::Phase::Rejected && !update.failedStage) {
        const auto& error = app.change.result;
        // Device upload failures carry the image GUID and no source file.
        update.failedGuid = error.guid;
        const bool upload = error.guid && error.file == r::File::None && error.fault == r::Fault::Block;
        update.failedStage = upload ? uint64_t(r::Phase::Uploading) : update.lastPhase;
    }
    if (!Settled(phase)) {
        update.lastPhase = uint64_t(phase);
    } else if (collect) {
#if defined(NOVA_GRAPHICS_TESTS)
        if (update.rejectUpload) {
            const Status reset = g::test::RejectUpload(*app.config.display, 0);
            if (reset != Status::Ok) {
                return reset;
            }
            update.rejectUpload = false;
        }
#endif
        app.changeOwner = 0;
        return r::CollectUpdate(store, update.pending).status;
    }
    return Status::Ok;
}

struct Args {
    const char* next;
    uint32_t left;

    void Skip(uint32_t size) noexcept {
        const uint32_t count = size + (left > size ? 1u : 0u);
        next += count;
        left -= count;
    }

    bool Take(const char* word) noexcept {
        const size_t size = strlen(word);
        if (size > left || (size != left && next[size] != ' ') || memcmp(next, word, size)) {
            return false;
        }
        Skip(static_cast<uint32_t>(size));
        return true;
    }

    bool Check(uint64_t expected) noexcept {
        char digits[21]{};
        uint32_t start = 20;
        do {
            digits[--start] = static_cast<char>('0' + expected % 10);
            expected /= 10;
        } while (expected);
        return Take(digits + start);
    }

    bool Digest(const r::Digest& expected) noexcept {
        constexpr char hex[] = "0123456789abcdef";
        char text[65]{};
        uint32_t cursor = 0;
        for (uint8_t part : expected.bytes) {
            text[cursor++] = hex[part >> 4];
            text[cursor++] = hex[part & 15];
        }
        return Take(text);
    }
};

bool MatchesPlacement(Args& args, const w::TextureUpdate& field) noexcept {
    const auto& component = field.component;
    const auto& entity = component.entity;
    const auto& world = entity.world;
    const auto& key = field.before.key;
    if (field.siteCount != 1 || field.sites[0] != 20 || field.root != 0xc300000000000023ull ||
        field.asset != 0xc300000000000022ull || field.node != 1 || key.hasLocalId != 1) {
        return false;
    }
    const uint64_t values[] = {world.store,
                               world.slot,
                               world.generation,
                               field.collection.slot,
                               field.collection.generation,
                               entity.slot,
                               entity.generation,
                               component.type,
                               component.slot,
                               component.generation,
                               field.revision,
                               field.localId,
                               field.field,
                               field.root,
                               field.asset,
                               field.node,
                               field.siteCount,
                               field.sites[0],
                               field.before.lease,
                               key.guid,
                               key.localId,
                               key.variant};
    for (uint64_t value : values) {
        if (!args.Check(value)) {
            return false;
        }
    }
    return true;
}

Status Publish(App& app, const t::Request& request, Args args) noexcept {
    auto& update = app.update;
    if (update.pending.change.serial || update.layer == 3) {
        return Status::Conflict;
    }
    const bool nested = app.scenes.nested;
    const uint32_t next = app.current.delivery == update.catalogs[0].delivery ? 1u : 0u;
    const auto& target = update.catalogs[next];
    if ((nested && !next) || !args.Digest(target.delivery) || !args.Digest(target.sourceMap)) {
        return Status::Incompatible;
    }
    if (!args.Digest(app.current.delivery) || !args.Digest(app.current.sourceMap) || !args.Check(update.gate.device) ||
        !args.Check(update.gate.generation) || !args.Check(update.gate.write) || !args.Check(update.layer)) {
        return Status::Stale;
    }
    if (nested) {
        if (update.gate.write == UINT64_MAX) {
            return Status::Capacity;
        }
        if (update.layer != 2 || !MatchesPlacement(args, update.live.field)) {
            return Status::Stale;
        }
    }
    if (args.left) {
        return Status::Invalid;
    }

    const auto previous = update.gate.session;
    update.gate.session = request.session;
    const r::UpdateSpec spec{&update.gate, update.gate, target.sourceMap, nested ? &update.live.field : nullptr};
    auto& store = *app.resources.store;
    const auto result = r::QueueUpdate(store, app.current.version, app.inputs[next], spec, update.pending);
    if (result.status != Status::Ok) {
        update.gate.session = previous;
        return result.status;
    }
    app.changeOwner = request.session;
    update.accepted = update.pending.change.serial;
    update.acceptedSession = request.session;
    update.acceptedSeq = request.seq;
    update.prepared = 0;
    update.published = 0;
    update.failedStage = 0;
    update.failedGuid = 0;
    update.lastPhase = uint64_t(r::Phase::Directory);
    update.fenced = false;
    return InspectUpdate(app, false);
}

// A same-value runtime write still takes precedence over the source layer.
Status Override(App& app, bool clear) noexcept {
    auto& update = app.update;
    if (!app.scenes.nested || app.current.delivery != update.catalogs[0].delivery || (clear && update.layer != 3) ||
        update.edit.serial) {
        return Status::Conflict;
    }
    if (update.gate.write == UINT64_MAX) {
        return Status::Capacity;
    }
    auto& worlds = *app.worlds.store;
    w::Edit edit{};
    const auto& live = update.live.field;
    const auto opened = w::Begin(worlds, live.component.entity.world, edit);
    if (opened.status != Status::Ok) {
        return opened.status;
    }
    w::Field image{live.field, w::FieldKind::Texture};
    image.texture = live.before.key;
    w::Outcome result = w::StageField(worlds, edit, live.component, image);
    if (result.status == Status::Ok) {
        uint32_t required = 0;
        result = w::Commit(worlds, edit, nullptr, 0, required);
    }
    if (result.status != Status::Ok) {
        const auto discarded = w::Discard(worlds, edit);
        return discarded.status == Status::Ok ? result.status : Status::Failed;
    }
    ++update.gate.write;
    update.layer = clear ? 2u : 3u;
    return InspectScene(app);
}

Status Discard(App& app) noexcept {
    auto& edit = app.update.edit;
    if (!edit.serial) {
        return Status::Conflict;
    }
    const auto discarded = w::Discard(*app.worlds.store, edit);
    if (discarded.status == Status::Ok) {
        edit = {};
    }
    return discarded.status;
}
} // namespace

Status SyncUpdate(App& app) noexcept {
    auto& update = app.update;
    nova::RuntimeInfo runtime{};
    const Status queried = nova::QueryRuntime(app.runtime, runtime);
    if (queried != Status::Ok) {
        return queried;
    }
    if (runtime.stopRequested || runtime.state != nova::RuntimeState::Ready) {
        return InspectUpdate(app, false);
    }
    update.gate.device = app.stats.device;
    const Status status = InspectUpdate(app, true);
    return status == Status::Ok ? InspectScene(app) : status;
}

Status UpdateFrame(App& app) noexcept {
    const Status status = InspectUpdate(app, false);
    return status == Status::Ok ? InspectScene(app) : status;
}

void RevokeUpdate(App& app) noexcept {
    auto& update = app.update;
    update.gate.session = 0;
    update.visible = 2;
    if (update.edit.serial && Discard(app) != Status::Ok) {
        app.Finish(true);
    }
    for (auto& entry : update.history) {
        entry = {};
    }
    update.cursor = 0;
#if defined(NOVA_GRAPHICS_TESTS)
    if (update.rejectUpload && g::test::RejectUpload(*app.config.display, 0) != Status::Ok) {
        app.Finish(true);
    }
    update.rejectUpload = false;
#endif
}

Status CommandUpdate(void* context, const t::Request& request, const char* text, uint32_t size) noexcept {
    auto& app = *static_cast<App*>(context);
    auto& update = app.update;
    Args args{text, size};
    if (!app.control || !update.enabled || app.state != t::State::Paused || !request.session ||
        (update.gate.session && request.session != update.gate.session)) {
        return Status::Conflict;
    }
    if (args.Take("publish")) {
        return Publish(app, request, args);
    }
    if (args.Take("show")) {
        const uint32_t visible = args.Take("both") ? 2u : args.Take("main") ? 1u : args.Take("none") ? 0u : 3u;
        if (visible > 2 || args.left) {
            return Status::Invalid;
        }
        update.visible = visible;
        return Status::Ok;
    }
    if (memchr(text, ' ', size)) {
        return Status::Invalid;
    }
    if (args.Take("revoke")) {
        if (!update.pending.change.serial || update.gate.generation == UINT64_MAX || update.fenced) {
            return Status::Conflict;
        }
        update.fenced = true;
        ++update.gate.generation;
        return Status::Ok;
    }
    if (args.Take("override")) {
        return Override(app, false);
    }
    if (args.Take("clear")) {
        return Override(app, true);
    }
    if (args.Take("edit")) {
        if (!app.scenes.nested || update.edit.serial) {
            return Status::Conflict;
        }
        return w::Begin(*app.worlds.store, app.scenes.worlds[1], update.edit).status;
    }
    if (args.Take("discard")) {
        return Discard(app);
    }
#if defined(NOVA_GRAPHICS_TESTS)
    if (args.Take("fault")) {
        if (update.pending.change.serial || update.rejectUpload) {
            return Status::Conflict;
        }
        const Status armed = g::test::RejectUpload(*app.config.display, app.scenes.nested ? 2u : 1u);
        update.rejectUpload = armed == Status::Ok;
        return armed;
    }
#endif
    return Status::Invalid;
}
} // namespace sample_app
