#include "suite.hpp"

#include <string.h>

namespace check {
namespace {
enum Stage : uint32_t {
    Initial,
    MissingSlice,
#if defined(NOVA_GRAPHICS_TESTS)
    FailedUpload,
#endif
    ToB,
    BackToA,
    Complete
};

constexpr w::TextureKey kTip{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant};

w::Version WorldVersion(const r::Version& version) noexcept {
    w::Version result{version.runtime, {}, version.mount, version.device};
    memcpy(result.revision, version.revision.bytes, sizeof(result.revision));
    return result;
}

// The same image has two independently held World bindings.
bool Bindings(Suite& s) noexcept {
    NOVA_CHECK(s.scenes.sprites[0].entity.world != s.scenes.sprites[1].entity.world);
    uint64_t firstLease = 0;
    for (const w::ComponentRef& sprite : s.scenes.sprites) {
        w::ComponentView view{};
        NOVA_CHECK(w::ReadComponent(s.Worlds(), sprite, view).status == Status::Ok);
        NOVA_CHECK(view.ref == sprite && view.bindingCount == 1 && view.bindings && view.bindings[0].field == 1);
        const w::Binding& binding = view.bindings[0].binding;
        NOVA_CHECK(binding.key == kTip && binding.version == WorldVersion(s.current.version));
        NOVA_CHECK(binding.lease && binding.lease != firstLease);
        firstLease = binding.lease;
    }
    return true;
}

bool History(Suite& s, nova::FrameToken expected) noexcept {
    const Status status = expected.frameId ? Status::Ok : Status::Unavailable;
    nova::FrameToken first{};
    NOVA_CHECK(g::First(s.Screen(), kBlade, first) == status);
    NOVA_CHECK(!expected.frameId || first == expected);
    for (const w::ComponentRef& sprite : s.scenes.sprites) {
        first = {};
        NOVA_CHECK(g::First(s.Screen(), sprite, 1, kBlade, first) == status);
        NOVA_CHECK(!expected.frameId || first == expected);
    }
    return true;
}

// Submit the detached reader from the original A using the new frame and build.
// Even when A returns, its matching digest cannot revive the first mount.
bool RejectOldDraw(Suite& s) noexcept {
    const r::Lease& old = s.leases[0];
    NOVA_CHECK(old.version == s.saved.mount.version && old.key == kBlade && old.serial);
    r::View image{};
    NOVA_CHECK(r::Read(s.Assets(), old, image).status == Status::Ok);
    NOVA_CHECK(image.pixels && image.pixels[0] == 255 && image.pixels[1] == 0 && image.pixels[2] == 0 &&
               image.pixels[3] == 255);
    const r::Result check = r::Check(s.Assets(), old, s.current.version);
    NOVA_CHECK(check.status == Status::Stale && check.fault == r::Fault::Version);

    w::DirectDraw draw{};
    draw.texture = {kTip, WorldVersion(old.version), old.serial};
    w::DrawSpan span{};
    span.direct = &draw;
    span.count = 1;
    const w::DrawView view{1, 1, 1, 0, &span, 1};
    w::DrawRequest request{};
    request.frame = s.frame;
    memcpy(request.buildId, s.current.buildId.bytes, sizeof(request.buildId));
    request.version = WorldVersion(s.current.version);
    request.submission = s.submissions + 1;
    request.views = &view;
    request.viewCount = 1;
    g::Receipt out = s.saved;
    NOVA_CHECK(g::Draw(s.Screen(), s.Worlds(), s.frame, request, {}, out) == Status::Stale);
    NOVA_CHECK(out.token == s.saved.token && out.frame == s.saved.frame && out.submission == s.saved.submission);
    return true;
}

bool DrawPair(Suite& s) noexcept {
    NOVA_CHECK(Bindings(s));
    if (s.stage == ToB || s.stage == BackToA) {
        NOVA_CHECK(RejectOldDraw(s));
        NOVA_CHECK(History(s, {}));
    }
    return s.scenes.Draw(s);
}

bool ReadPair(Suite& s, uint32_t color, bool newMount) noexcept {
    const uint64_t nextFrame = s.frame.frameId + 1;
    const uint64_t nextSubmission = s.submissions + 1;
    const g::Token previous = s.receipt.token;
    NOVA_CHECK(s.Frame(2, true, DrawPair) && s.Refresh());

    const g::Receipt& receipt = s.receipt;
    NOVA_CHECK(s.frame == nova::FrameToken{s.runtime, nextFrame} && receipt.frame == s.frame && s.games == nextFrame);
    NOVA_CHECK(receipt.submission == nextSubmission && s.submissions == nextSubmission &&
               s.stats.submitted == nextSubmission && s.stats.presented == nextSubmission);
    NOVA_CHECK(receipt.mount.version == s.current.version && receipt.mount.buildId == s.current.buildId &&
               receipt.mount.delivery == s.current.delivery && receipt.mount.compatibility == s.current.compatibility);
    NOVA_CHECK(receipt.target == s.config.surface.target && receipt.targetGeneration == s.config.surface.generation);
    NOVA_CHECK(receipt.width == kWidth && receipt.height == kHeight && receipt.records == 2 && !receipt.redrawn);
    NOVA_CHECK(receipt.token.runtime == s.runtime && receipt.token.device == s.stats.device && receipt.token.epoch &&
               receipt.token.value > previous.value);
    NOVA_CHECK(!previous.value || (previous.device == receipt.token.device && previous.epoch == receipt.token.epoch));
    NOVA_CHECK(receipt.readback == Status::Ok && receipt.present == Status::Ok && s.Colors(color, color));

    // Check both full 16x16 regions and the clear area.
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            const uint32_t expected = x < 32 && y < 16 ? color : kBlack;
            NOVA_CHECK(s.Pixel(x, y) == expected);
        }
    }
    return History(s, newMount ? s.frame : s.saved.frame);
}

bool Prepare(Suite& s, Stage stage, uint32_t index) noexcept {
    NOVA_CHECK(nova::SetSuspended(s.runtime, true) == Status::Ok);
    NOVA_CHECK(s.Queue(index));
    s.stage = stage;
    return true;
}

bool Retained(Suite& s) noexcept {
    nova::InputState input{};
    NOVA_CHECK(nova::QueryInput(s.runtime, input) == Status::Ok && input.suspended);
    NOVA_CHECK(s.revision.ticket == s.ticket && s.revision.before == s.current.version &&
               s.revision.after == r::Version{} && s.revision.effective == nova::FrameToken{});
    NOVA_CHECK(s.current.version == s.receipt.mount.version && s.frame == s.receipt.frame &&
               s.games == s.frame.frameId && s.submissions == s.receipt.submission);
    return Bindings(s) && History(s, s.stage == BackToA ? s.frame : s.saved.frame);
}

bool Rejected(Suite& s, Status status, r::Fault fault, r::File file) noexcept {
    const r::Result result = s.revision.result;
    NOVA_CHECK(s.revision.phase == r::Phase::Rejected && result.status == status && result.fault == fault);
    NOVA_CHECK(result.file == file && result.guid == kBlade.guid);
    printf("switch reject=%s status=%u fault=%u guid=%016llx\n", file == r::File::Catalog ? "slice" : "upload",
           static_cast<unsigned>(status), static_cast<unsigned>(fault), static_cast<unsigned long long>(result.guid));
    NOVA_CHECK(s.stats.state == g::State::Ready && !s.stats.candidate && s.stats.uploads == 1);
    NOVA_CHECK(nova::SetSuspended(s.runtime, false) == Status::Ok);
    NOVA_CHECK(ReadPair(s, kRed, false));
    NOVA_CHECK(s.current.version == s.saved.mount.version && s.current.delivery == s.inputs[0].delivery);
    NOVA_CHECK(r::Check(s.Assets(), s.leases[0], s.current.version).status == Status::Ok);
    return true;
}

bool Publish(Suite& s, uint32_t index, uint32_t color) noexcept {
    const r::Version before = s.current.version;
    NOVA_CHECK(s.revision.phase == r::Phase::Ready && s.revision.result.status == Status::Ok);
    NOVA_CHECK(s.revision.bindings == 2 && !s.revision.placeholders);
    NOVA_CHECK(nova::SetSuspended(s.runtime, false) == Status::Ok);
    NOVA_CHECK(ReadPair(s, color, true));
    NOVA_CHECK(s.current.version.runtime == s.runtime && s.current.version.mount == before.mount + 1);
    NOVA_CHECK(s.current.delivery == s.inputs[index].delivery && s.current.buildId == s.saved.mount.buildId);
    NOVA_CHECK(s.revision.ticket == s.ticket && s.revision.phase == r::Phase::Published &&
               s.revision.result.status == Status::Ok && s.revision.before == before &&
               s.revision.after == s.current.version && s.revision.effective == s.frame);
    NOVA_CHECK(s.stats.state == g::State::Ready && s.stats.uploads == (index == 1 ? 2u : 3u));
    return true;
}
} // namespace

bool Switch(Suite& s) noexcept {
    // Readback, present and backend completion are independent receipts.
    if (s.receipt.token.value) {
        bool complete = false;
        NOVA_CHECK(g::Completed(s.Screen(), s.receipt.token, complete) == Status::Ok);
        if (!complete) {
            return true;
        }
    }
    if (s.stage == Initial) {
        NOVA_CHECK(s.current.delivery == s.inputs[0].delivery && History(s, {}));
        NOVA_CHECK(ReadPair(s, kRed, true));
        s.saved = s.receipt;
        NOVA_CHECK(r::Acquire(s.Assets(), kBlade, s.current.version, s.leases[0]).status == Status::Ok);
        return Prepare(s, MissingSlice, 2); // v05zero has slice 0 instead of the required slice 7.
    }
    if (s.stage == Complete) {
        NOVA_CHECK(r::Release(s.Assets(), s.leases[0]).status == Status::Ok && s.leases[0] == r::Lease{});
        return s.Done();
    }
    NOVA_CHECK(Retained(s));
    if (s.revision.result.status == Status::Pending) {
        return true;
    }
    switch (s.stage) {
        case MissingSlice:
            NOVA_CHECK(Rejected(s, Status::Invalid, r::Fault::LocalId, r::File::Catalog));
#if defined(NOVA_GRAPHICS_TESTS)
            // Both Worlds share B's only physical texture. Its first upload is also the last.
            NOVA_CHECK(g::test::RejectUpload(s.Screen(), 1) == Status::Ok);
            return Prepare(s, FailedUpload, 1);
        case FailedUpload:
            NOVA_CHECK(Rejected(s, Status::Failed, r::Fault::Block, r::File::None));
#endif
            return Prepare(s, ToB, 1);
        case ToB:
            NOVA_CHECK(Publish(s, 1, kGreen));
            NOVA_CHECK(s.current.version.revision != s.saved.mount.version.revision);
            return Prepare(s, BackToA, 0);
        case BackToA:
            NOVA_CHECK(Publish(s, 0, kRed));
            NOVA_CHECK(s.current.version.revision == s.saved.mount.version.revision &&
                       s.current.version.mount != s.saved.mount.version.mount);
            s.stage = Complete;
            return true;
        default:
            NOVA_CHECK(false);
            return false;
    }
}

} // namespace check
