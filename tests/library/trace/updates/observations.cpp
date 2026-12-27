#include "../app.hpp"

namespace sample_app {
namespace {
Status Observe(g::Display& display, const g::Receipt& receipt, r::Key key, const w::ComponentRef* component, bool drawn,
               Use& use) noexcept {
    nova::FrameToken first{};
    const Status status = component ? g::First(display, *component, 1, key, first) : g::First(display, key, first);
    if (status == Status::Unavailable && !drawn && !use.frame) {
        return Status::Ok;
    }
    if (status != Status::Ok) {
        return status;
    }
    // First identifies a frame. Only the matching draw supplies its submission number.
    if (!use.frame) {
        if (!drawn || first != receipt.frame) {
            return Status::Stale;
        }
        use.frame = first.frameId;
        use.submission = receipt.submission;
    } else if (first.runtime != receipt.frame.runtime || first.frameId != use.frame) {
        return Status::Stale;
    }
    if (drawn && !use.presented && receipt.mount.target == r::Target::Windows && receipt.present == Status::Ok) {
        use.presented = receipt.frame.frameId;
    }
    return Status::Ok;
}
} // namespace

Status RecordUse(App& app, const g::Receipt& receipt, const t::Frame* saved) noexcept {
    Updates& update = app.update;
    const r::MountInfo& mount = app.current;
    if (!app.config.display || receipt.redrawn || receipt.mount.version != mount.version ||
        receipt.frame.runtime != app.runtime || !receipt.submission || !update.visible || update.visible > 2) {
        return Status::Stale;
    }
    if (saved) {
        const t::Key expected{
            receipt.frame,   mount.buildId,      mount.version.revision, mount.version.mount,      mount.delivery,
            mount.sourceMap, receipt.submission, receipt.target,         receipt.targetGeneration, receipt.token};
        if (saved->key != expected) {
            return Status::Stale;
        }
    }

    const bool same = update.observedMount == mount.version.mount;
    Use texture = same ? update.firstTexture : Use{};
    Use main = same ? update.firstMain : Use{};
    Use preview = same ? update.firstPreview : Use{};
    const auto& bound = update.live.field.before.key;
    const r::Key actual{bound.guid, bound.localId, bound.hasLocalId, r::Kind::Texture, bound.variant};
    // Main always draws kBlade. A hidden preview may share it, or have its own replacement.
    const bool both = update.visible == 2;
    auto& display = *app.config.display;
    Status status = Observe(display, receipt, actual, nullptr, both || actual == kBlade, texture);
    if (status == Status::Ok) {
        status = Observe(display, receipt, kBlade, &app.scenes.sprites[0], true, main);
    }
    if (status == Status::Ok) {
        status = Observe(display, receipt, actual, &app.scenes.sprites[1], both, preview);
    }
    if (status != Status::Ok) {
        return status;
    }

    update.firstTexture = texture;
    update.firstMain = main;
    update.firstPreview = preview;
    update.observedMount = mount.version.mount;
    if (saved) {
        update.history[update.cursor] = {saved->key, update.live};
        constexpr uint32_t slots = sizeof(update.history) / sizeof(Frozen);
        update.cursor = (update.cursor + 1) % slots;
    }
    return Status::Ok;
}
} // namespace sample_app
