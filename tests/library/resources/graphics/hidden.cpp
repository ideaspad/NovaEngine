#include "suite.hpp"

#include <string.h>

namespace check {
namespace {

enum Stage : uint32_t { Initial, MissingSlice, WaitingForB, Published };

bool Frozen(Suite& s) noexcept {
    NOVA_CHECK(s.scenes.sprites[0].entity.world != s.scenes.sprites[1].entity.world);
    const r::Version& selected = s.current.version;
    for (uint32_t i = 0; i < 2; ++i) {
        const w::ComponentRef sprite = s.scenes.sprites[i];
        w::WorldInfo info{};
        w::ComponentView view{};
        NOVA_CHECK(w::QueryWorld(s.Worlds(), sprite.entity.world, info).status == Status::Ok);
        NOVA_CHECK(!info.advances && info.entities == 1 && info.components == 1);
        s.values[4 + i] = info.advances;
        NOVA_CHECK(w::ReadComponent(s.Worlds(), sprite, view).status == Status::Ok);
        NOVA_CHECK(view.ref == sprite && view.bindingCount == 1 && view.bindings && view.bindings[0].field == 1);
        const w::Binding& binding = view.bindings[0].binding;
        NOVA_CHECK(binding.lease &&
                   binding.key == w::TextureKey{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant});
        NOVA_CHECK(binding.version.runtime == s.runtime && binding.version.mount == selected.mount &&
                   binding.version.device == selected.device &&
                   !memcmp(binding.version.revision, selected.revision.bytes, sizeof(selected.revision.bytes)));
        if (s.stage == Initial) {
            s.values[i] = info.revision;
            s.values[2 + i] = binding.lease;
        }
        NOVA_CHECK(s.values[i] == info.revision && s.values[2 + i] == binding.lease);
    }
    NOVA_CHECK(s.values[2] != s.values[3]);
    return true;
}

bool History(Suite& s, uint64_t main, uint64_t preview) noexcept {
    nova::FrameToken first{};
    NOVA_CHECK(g::First(s.Screen(), kBlade, first) == (main ? Status::Ok : Status::Unavailable));
    if (main) {
        NOVA_CHECK(first == nova::FrameToken{s.runtime, main});
    }
    s.values[6] = first.frameId;
    const uint64_t frames[]{main, preview};
    for (uint32_t i = 0; i < 2; ++i) {
        const w::ComponentRef sprite = s.scenes.sprites[i];
        first = {};
        NOVA_CHECK(g::First(s.Screen(), sprite, 1, kBlade, first) == (frames[i] ? Status::Ok : Status::Unavailable));
        if (frames[i]) {
            NOVA_CHECK(first == nova::FrameToken{s.runtime, frames[i]});
        }
        s.values[7 + i] = first.frameId;
        NOVA_CHECK(g::First(s.Screen(), sprite, 2, kBlade, first) == Status::Unavailable);
    }
    // Using a slice does not submit the entire texture or an explicit slice zero.
    NOVA_CHECK(g::First(s.Screen(), r::Key{kBlade.guid, 0, 0, r::Kind::Texture}, first) == Status::Unavailable);
    NOVA_CHECK(g::First(s.Screen(), r::Key{kBlade.guid, 0, 1, r::Kind::Texture}, first) == Status::Unavailable);
    return true;
}

bool Accepted(Suite& s, uint64_t id, uint32_t color, bool both) noexcept {
    const g::Receipt& receipt = s.receipt;
    NOVA_CHECK(s.frame == nova::FrameToken{s.runtime, id} && s.games == id && receipt.frame == s.frame);
    NOVA_CHECK(receipt.records == (both ? 2u : 1u) && receipt.submission == s.submissions && !receipt.redrawn);
    NOVA_CHECK(receipt.mount.version == s.current.version && receipt.mount.delivery == s.current.delivery &&
               receipt.mount.buildId == s.current.buildId);
    NOVA_CHECK(receipt.width == kWidth && receipt.height == kHeight && receipt.target == s.config.surface.target &&
               receipt.targetGeneration == s.config.surface.generation);
    NOVA_CHECK(receipt.token.runtime == s.runtime && receipt.token.device == s.stats.device && receipt.token.epoch &&
               receipt.token.value > s.saved.token.value && receipt.readback == Status::Ok &&
               receipt.present == Status::Ok);
    NOVA_CHECK(s.Colors(color, both ? color : kBlack));
    return Frozen(s);
}

bool PausedOnA(Suite& s, uint64_t id) noexcept {
    nova::InputState state{};
    NOVA_CHECK(nova::QueryInput(s.runtime, state) == Status::Ok && state.suspended);
    NOVA_CHECK(s.frame == nova::FrameToken{s.runtime, id} && s.games == id && s.submissions == s.saved.submission);
    NOVA_CHECK(s.current.version == s.saved.mount.version && s.current.delivery == s.inputs[0].delivery);
    NOVA_CHECK(s.revision.ticket == s.ticket && s.revision.before == s.current.version &&
               s.revision.after == r::Version{} && s.revision.effective == nova::FrameToken{});
    return Frozen(s) && History(s, 1, 1);
}

bool FirstDraw(Suite& s) noexcept {
    // Publication happens at BeginFrame. Neither the upload nor the rebind
    // is a submission, including for the preview that remains offscreen.
    NOVA_CHECK(s.current.version.mount == s.saved.mount.version.mount + 1 &&
               s.current.version.revision != s.saved.mount.version.revision &&
               s.current.delivery == s.inputs[1].delivery);
    NOVA_CHECK(Frozen(s) && History(s, 0, 0));
    return s.scenes.Draw(s);
}

bool PublishedAt61(Suite& s) noexcept {
    NOVA_CHECK(s.Refresh());
    NOVA_CHECK(s.revision.phase == r::Phase::Published && s.revision.ticket == s.ticket &&
               s.revision.result.status == Status::Ok && s.revision.bindings == 2 && !s.revision.placeholders);
    NOVA_CHECK(s.revision.before == s.saved.mount.version && s.revision.after == s.current.version &&
               s.revision.effective == nova::FrameToken{s.runtime, 61});
    return true;
}

} // namespace

bool Hidden(Suite& s) noexcept {
    switch (s.stage) {
        case Initial:
            NOVA_CHECK(History(s, 0, 0));
            NOVA_CHECK(s.Frame(2) && Accepted(s, 1, kRed, true) && History(s, 1, 1));
            s.saved = s.receipt;
            NOVA_CHECK(nova::SetSuspended(s.runtime, true) == Status::Ok);
            NOVA_CHECK(s.Queue(2)); // v05zero keeps the texture but omits required slice 7.
            s.stage = MissingSlice;
            return true;
        case MissingSlice: {
            NOVA_CHECK(PausedOnA(s, 1));
            if (s.revision.result.status == Status::Pending) {
                return true;
            }
            const r::Result failure = s.revision.result;
            NOVA_CHECK(s.revision.phase == r::Phase::Rejected && failure.status == Status::Invalid &&
                       failure.fault == r::Fault::LocalId && failure.file == r::File::Catalog &&
                       failure.guid == kBlade.guid);
            NOVA_CHECK(nova::SetSuspended(s.runtime, false) == Status::Ok);
            // Real no-submit frames advance only the host clock.
            for (uint64_t id = 2; id < 60; ++id) {
                NOVA_CHECK(s.Frame(0, false) && s.frame.frameId == id && s.submissions == s.saved.submission);
            }
            NOVA_CHECK(s.Frame(2) && Accepted(s, 60, kRed, true) && History(s, 1, 1));
            NOVA_CHECK(s.current.version == s.saved.mount.version);
            s.saved = s.receipt;
            NOVA_CHECK(nova::SetSuspended(s.runtime, true) == Status::Ok);
            NOVA_CHECK(s.Queue(1));
            s.stage = WaitingForB;
            return true;
        }
        case WaitingForB:
            NOVA_CHECK(PausedOnA(s, 60));
            if (s.revision.result.status == Status::Pending) {
                return true;
            }
            NOVA_CHECK(s.revision.phase == r::Phase::Ready && s.revision.result.status == Status::Ok);
            NOVA_CHECK(nova::SetSuspended(s.runtime, false) == Status::Ok);
            NOVA_CHECK(s.Frame(1, true, FirstDraw) && Accepted(s, 61, kGreen, false));
            NOVA_CHECK(PublishedAt61(s) && History(s, 61, 0));
            s.stage = Published;
            return true;
        case Published: {
            const uint64_t next = s.frame.frameId + 1;
            NOVA_CHECK(next >= 62 && next <= 65);
            const bool both = next >= 64;
            NOVA_CHECK(s.Frame(both ? 2u : 1u) && Accepted(s, next, kGreen, both));
            NOVA_CHECK(PublishedAt61(s) && History(s, 61, both ? 64 : 0));
            if (next == 65) {
                printf("hidden rejected=LocalId effective=%llu slice=%llu main=%llu preview=%llu advances=%llu,%llu "
                       "stable=%llu\n",
                       static_cast<unsigned long long>(s.revision.effective.frameId),
                       static_cast<unsigned long long>(s.values[6]), static_cast<unsigned long long>(s.values[7]),
                       static_cast<unsigned long long>(s.values[8]), static_cast<unsigned long long>(s.values[4]),
                       static_cast<unsigned long long>(s.values[5]), static_cast<unsigned long long>(s.frame.frameId));
                return s.Done();
            }
            return true;
        }
        default:
            NOVA_CHECK(false);
            return false;
    }
}
} // namespace check
