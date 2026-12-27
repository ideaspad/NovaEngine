#include "suite.hpp"

#include <string.h>

namespace check {
namespace {
// Keep the real draw's submission id free until the output matches the surface.
bool Viewport(Suite& s, const w::DrawView& view) noexcept {
    const auto& v = s.current.version;
    w::DrawRequest req{s.frame, {}, {v.runtime, {}, v.mount, v.device}, s.submissions + 1, &view, 1};
    memcpy(req.version.revision, v.revision.bytes, sizeof(req.version.revision));
    memcpy(req.buildId, s.current.buildId.bytes, sizeof(req.buildId));
    g::Receipt seen{};
    seen.submission = UINT64_MAX;
    const auto refused = [&](const g::Output& out, Status expected) noexcept {
        NOVA_CHECK(g::Draw(s.Screen(), s.Worlds(), s.frame, req, out, seen) == expected);
        NOVA_CHECK(!seen.frame.frameId && !seen.token.value && seen.submission == UINT64_MAX);
        return true;
    };

    req.submission = 0;
    NOVA_CHECK(refused({}, Status::Invalid));
    req.submission = s.submissions + 1;
    req.buildId[0] ^= 1;
    NOVA_CHECK(refused({}, Status::Incompatible));
    req.buildId[0] ^= 1;
    ++req.frame.frameId;
    NOVA_CHECK(refused({}, Status::Stale));
    --req.frame.frameId;
    g::Output out{};
    out.readback = {nullptr, 4};
    NOVA_CHECK(refused(out, Status::Invalid));
    out.readback = {s.pixels, sizeof(s.pixels) - 1};
    NOVA_CHECK(refused(out, Status::Capacity));
    out = {};
    out.areaCount = 1;
    NOVA_CHECK(refused(out, Status::Invalid));
    g::Rect clip{1, 0, kWidth, kHeight};
    out.areas = &clip;
    NOVA_CHECK(refused(out, Status::Invalid));
    clip = {0, 0, 0, kHeight};
    NOVA_CHECK(refused(out, Status::Invalid));
    clip = {0, 0, kWidth, kHeight};
    g::Stats before{};
    NOVA_CHECK(g::Inspect(s.Screen(), before) == Status::Ok && before.submitted == s.submissions);
    NOVA_CHECK(s.Draw(&view, 1, out));
    NOVA_CHECK(refused(out, Status::Conflict));
    return true;
}

bool Confirm(Suite& s) noexcept {
    w::DrawSpan spans[2]{};
    uint32_t held = 0;
    for (; held < 2; ++held) {
        auto& row = spans[held].scene;
        row.component = s.scenes.sprites[held];
        row.textureField = 1;
        if (w::Capture(s.Worlds(), row.component.entity.world, row.snapshot).status != Status::Ok) {
            break;
        }
    }
    bool ok = held == 2 && Viewport(s, {1, 1, 1, 0, spans, held});
    while (held) {
        if (w::ReleaseSnapshot(s.Worlds(), spans[--held].scene.snapshot).status != Status::Ok) {
            ok = false;
        }
    }
    return ok;
}
} // namespace

bool Invalid(Suite& s) noexcept {
    if (s.stage == 0) {
        NOVA_CHECK(g::Open(s.Assets(), s.config) == Status::Conflict);
        bool complete = true;
        NOVA_CHECK(g::Completed(s.Screen(), {}, complete) == Status::Invalid && complete);
        NOVA_CHECK(s.Frame(2, true, Confirm) && s.Colors(kRed, kRed));
        s.saved = s.receipt;
        s.files[1].corrupt = r::File::Startup;
        s.files[1].at = 144;
        s.stage = 1;
        return s.Queue(1);
    }
    if (s.revision.result.status == Status::Pending) {
        return true;
    }
    NOVA_CHECK(s.current.version == s.saved.mount.version && s.stats.submitted == s.stage);
    if (s.stage == 1) {
        NOVA_CHECK(s.revision.phase == r::Phase::Rejected && s.revision.result.status == Status::Invalid &&
                   s.revision.result.file == r::File::Startup && s.revision.result.fault == r::Fault::Digest);
        NOVA_CHECK(s.Frame(2, true, Confirm) && s.Colors(kRed, kRed));
        NOVA_CHECK(s.current.version == s.saved.mount.version);
        s.files[1].corrupt = r::File::None;
        s.files[1].at = UINT64_MAX;
        const auto rejected = s.ticket;
        s.stage = 2;
        NOVA_CHECK(s.Queue(1) && s.ticket.serial > rejected.serial);
        return true;
    }
    NOVA_CHECK(s.stage == 2 && s.revision.phase == r::Phase::Ready);
    NOVA_CHECK(s.Frame(2, true, Confirm) && s.Colors(kGreen, kGreen));
    NOVA_CHECK(s.current.delivery == s.inputs[1].delivery &&
               s.current.version.mount == s.saved.mount.version.mount + 1 && s.revision.effective == s.frame &&
               s.revision.phase == r::Phase::Published);
    NOVA_CHECK(s.submissions == 3 && s.stats.submitted == 3 && s.stats.presented == 3);
#if defined(NOVA_GRAPHICS_TESTS)
    // The previous read completed. Its ticket must not be accepted once the
    // backend is isolated. Only the independent shutdown marker can drain it.
    NOVA_CHECK(g::test::QuarantineForStop(s.Screen()) == Status::Ok);
    NOVA_CHECK(s.Refresh() && s.stats.state == g::State::Quarantined);
    bool finished = false;
    NOVA_CHECK(g::Completed(s.Screen(), s.receipt.token, finished) == Status::Stale && !finished);
    NOVA_CHECK(g::test::QuarantineForStop(s.Screen()) == Status::Conflict);
    puts("isolatedDrain armed=1 stale=1");
#endif
    puts("invalid refused=27 repaired=1");
    return s.Done();
}
} // namespace check
