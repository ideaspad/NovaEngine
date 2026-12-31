#include "suite.hpp"

#include <string.h>

namespace check {
namespace {

constexpr r::Key kZero{kBlade.guid, 0, 1, r::Kind::Texture};
constexpr r::Key kWhole{kBlade.guid, 0, 0, r::Kind::Texture};
constexpr r::Choice kChoices[]{{kBlade, kZero}, {kZero, kBlade}, {kWhole, {}}};
constexpr uint32_t kInputs[]{0, 1, 2, 0};

w::Binding Binding(const r::Lease& lease) noexcept {
    w::Binding result{};
    result.key = {lease.key.guid, lease.key.localId, lease.key.hasLocalId, lease.key.variant};
    result.version.runtime = lease.version.runtime;
    result.version.mount = lease.version.mount;
    result.version.device = lease.version.device;
    memcpy(result.version.revision, lease.version.revision.bytes, sizeof(result.version.revision));
    result.lease = lease.serial;
    return result;
}

bool Used(Suite& s, r::Key key, r::Batch batch, nova::FrameToken expected) noexcept {
    nova::FrameToken found{s.runtime, UINT64_MAX};
    const auto before = found;
    const Status status = batch.serial ? g::First(s.Screen(), batch, key, found) : g::First(s.Screen(), key, found);
    if (expected.frameId) {
        NOVA_CHECK(status == Status::Ok && found == expected);
    } else {
        NOVA_CHECK(status == Status::Unavailable && found == before);
    }
    return true;
}

// The first two choices converge on one actual slice, but they do not
// necessarily make their first submission in the same frame.
bool History(Suite& s, r::Key actual, nova::FrameToken first, nova::FrameToken second) noexcept {
    const r::Key absent = actual == kBlade ? kZero : kBlade;
    NOVA_CHECK(Used(s, actual, {}, first) && Used(s, absent, {}, {}) && Used(s, kWhole, {}, first));
    NOVA_CHECK(Used(s, actual, s.batches[0], first) && Used(s, actual, s.batches[1], second));
    NOVA_CHECK(Used(s, kWhole, s.batches[2], first) && Used(s, actual, s.batches[2], {}));
    for (uint32_t i = 0; i < 2; ++i) {
        NOVA_CHECK(Used(s, absent, s.batches[i], {}) && Used(s, kWhole, s.batches[i], {}));
    }
    return true;
}

bool Rejected(Suite& s, const w::DrawRequest& request, const g::Output& output, Status expected) noexcept {
    g::Stats before{};
    NOVA_CHECK(g::Inspect(s.Screen(), before) == Status::Ok);
    g::Receipt result = s.receipt;
    result.records = UINT32_MAX;
    NOVA_CHECK(g::Draw(s.Screen(), s.Worlds(), s.frame, request, output, result) == expected);
    NOVA_CHECK(result.records == UINT32_MAX && result.token == s.receipt.token && result.frame == s.receipt.frame &&
               result.submission == s.receipt.submission);
    g::Stats after{};
    NOVA_CHECK(g::Inspect(s.Screen(), after) == Status::Ok);
    NOVA_CHECK(after.submitted == before.submitted && after.presented == before.presented);
    return true;
}

bool Submit(Suite& s) noexcept {
    const bool repeat = (s.stage & 1u) != 0;
    const uint32_t input = kInputs[s.stage / 2];
    const r::Key actual = input == 2 ? kZero : kBlade;
    const nova::FrameToken first = repeat ? s.saved.frame : nova::FrameToken{};
    NOVA_CHECK(s.current.delivery == s.inputs[input].delivery && History(s, actual, first, {}));
    for (uint32_t i = 0; i < 3; ++i) {
        r::Selection selected{};
        NOVA_CHECK(r::Selected(s.Assets(), s.batches[i], selected).status == Status::Ok);
        NOVA_CHECK(selected.version == s.current.version && selected.choice.requested == kChoices[i].requested &&
                   selected.choice.fallback == kChoices[i].fallback && selected.actual == (i == 2 ? kWhole : actual));
        NOVA_CHECK(selected.placeholder == (selected.actual != selected.choice.requested));
    }

    const uint32_t right = repeat ? 1 : 2;
    w::DirectDraw rows[2]{};
    w::DrawSpan spans[2]{};
    w::DrawView views[2]{};
    // On the repeat both records use the same physical image and scissor.
    // The viewport partitions must still produce separate draw commands.
    const g::Rect shared{0, 0, 32, 16};
    const g::Rect areas[]{repeat ? shared : g::Rect{0, 0, 16, 16}, repeat ? shared : g::Rect{16, 0, 16, 16}};
    // Both inputs have source (span 0, item 0). Reverse the map to require
    // the original partition index rather than the batch array position.
    g::BatchItem entries[]{{1, 0, 0, s.batches[right]}, {0, 0, 0, s.batches[0]}};
    const g::Output output{areas, 2, entries, 2};
    for (uint32_t i = 0; i < 2; ++i) {
        NOVA_CHECK(r::AcquireBatch(s.Assets(), entries[1 - i].batch, s.leases[i]).status == Status::Ok);
        NOVA_CHECK(s.leases[i].version == s.current.version);
        rows[i].texture = Binding(s.leases[i]);
        rows[i].transform = {16, 0, repeat && i ? 16.f : 0.f, 0, 16, 0};
        spans[i].direct = &rows[i];
        spans[i].count = 1;
        views[i] = {i + 1u, 1, 1, 0, &spans[i], 1};
    }
    w::DrawRequest request{};
    request.frame = s.frame;
    request.version = rows[0].texture.version;
    request.submission = s.submissions + 1;
    memcpy(request.buildId, s.current.buildId.bytes, sizeof(request.buildId));
    request.views = views;
    request.viewCount = 2;

    // Fail on the second record after a valid first row. No failed attempt
    // may publish history or consume the submission number.
    entries[0].batch = {s.runtime, s.values[0]};
    NOVA_CHECK(Rejected(s, request, output, Status::Stale));
    entries[0].batch = s.batches[right];
    entries[0].view = 0;
    NOVA_CHECK(Rejected(s, request, output, Status::Conflict));
    entries[0].view = 1;
    if (!repeat) {
        entries[0].batch = s.batches[0];
        NOVA_CHECK(Rejected(s, request, output, Status::Conflict));
        entries[0].batch = s.batches[right];
    }
    if (s.stage >= 2) {
        const r::Lease& old = s.leases[3];
        NOVA_CHECK(r::Check(s.Assets(), old, s.current.version).status == Status::Stale);
        rows[0].texture = Binding(old);
        NOVA_CHECK(Rejected(s, request, output, Status::Stale));
        rows[0].texture = Binding(s.leases[0]);
    }
    NOVA_CHECK(History(s, actual, first, {}));
    NOVA_CHECK(s.Draw(views, 2, output));
    NOVA_CHECK(s.receipt.drawCalls == 2);
    g::Stats submitted{};
    NOVA_CHECK(g::Inspect(s.Screen(), submitted) == Status::Ok);
    NOVA_CHECK(submitted.vertexBytes >= 2 * 6 * 48 && submitted.peakVertexBytes >= submitted.vertexBytes);
    NOVA_CHECK(s.receipt.submission == request.submission && s.receipt.frame == s.frame && s.receipt.records == 2 &&
               s.receipt.mount.version == s.current.version && s.receipt.mount.delivery == s.current.delivery &&
               s.receipt.mount.buildId == s.current.buildId && !s.receipt.redrawn);
    NOVA_CHECK(Rejected(s, request, output, Status::Conflict));
    ++s.values[1];
    s.values[2] += s.receipt.records;
    NOVA_CHECK(History(s, actual, repeat ? first : s.frame, repeat ? s.frame : nova::FrameToken{}));
    return true;
}

bool DrawDirect(Suite& s) noexcept {
    bool ok = Submit(s);
    for (uint32_t i = 2; i; --i) {
        r::Lease& lease = s.leases[i - 1];
        if (lease.serial && r::Release(s.Assets(), lease).status != Status::Ok) {
            ok = false;
        }
    }
    return ok;
}

bool Begin(Suite& s) noexcept {
    NOVA_CHECK(s.count == 3 && !s.scenes.sprites[0].generation && !s.scenes.sprites[1].generation);
    r::Batch old{};
    NOVA_CHECK(r::Track(s.Assets(), {kBlade}, old).status == Status::Ok);
    s.values[0] = old.serial;
    NOVA_CHECK(r::Untrack(s.Assets(), old).status == Status::Ok && old == r::Batch{});
    for (uint32_t i = 0; i < 3; ++i) {
        NOVA_CHECK(r::Track(s.Assets(), kChoices[i], s.batches[i]).status == Status::Ok);
        NOVA_CHECK(s.batches[i].serial != s.values[0]);
    }
    NOVA_CHECK(r::AcquireBatch(s.Assets(), s.batches[0], s.leases[3]).status == Status::Ok);
    return true;
}

} // namespace

bool Direct(Suite& s) noexcept {
    NOVA_CHECK(s.stage < 8);
    const bool repeat = (s.stage & 1u) != 0;
    const uint32_t input = kInputs[s.stage / 2];
    if (!s.stage) {
        NOVA_CHECK(Begin(s));
    } else if (!repeat) {
        NOVA_CHECK(s.current.version == s.saved.mount.version && s.revision.before == s.current.version);
        if (s.revision.phase != r::Phase::Ready) {
            NOVA_CHECK(s.revision.result.status == Status::Pending);
            return true;
        }
    }
    NOVA_CHECK(s.Frame(2, true, DrawDirect) && s.Refresh());
    NOVA_CHECK(s.receipt.present == Status::Ok && s.receipt.readback == Status::Ok && s.receipt.token.value);
    const uint32_t color = input == 1 ? kGreen : kRed;
    // (18,2) is in texel (0,0) for both the whole 2x2 image and its 1x1 slice.
    NOVA_CHECK(s.Pixel(8, 8) == color && s.Pixel(18, 2) == color && s.Pixel(40, 8) == kBlack);
    if (!repeat) {
        if (s.stage) {
            NOVA_CHECK(s.revision.phase == r::Phase::Published && s.revision.effective == s.frame &&
                       s.revision.after == s.current.version && s.revision.before == s.saved.mount.version &&
                       s.revision.bindings == 3 && s.revision.placeholders == 1);
        }
        if (s.stage == 6) {
            NOVA_CHECK(s.current.version.revision == s.leases[3].version.revision &&
                       s.current.version.mount != s.leases[3].version.mount);
        }
        s.saved = s.receipt;
    } else {
        NOVA_CHECK(s.receipt.mount.version == s.saved.mount.version && s.receipt.frame != s.saved.frame);
    }
    ++s.stage;
    if (s.stage == 8) {
        NOVA_CHECK(s.games == 8 && s.submissions == 8 && s.values[1] == 8 && s.values[2] == 16);
        NOVA_CHECK(r::Release(s.Assets(), s.leases[3]).status == Status::Ok);
        // Retiring a submitted batch preserves its own history. A replacement
        // with the same choice has no submission, even if it reuses a slot.
        const r::Batch retired = s.batches[0];
        NOVA_CHECK(r::Untrack(s.Assets(), s.batches[0]).status == Status::Ok);
        NOVA_CHECK(r::Track(s.Assets(), kChoices[0], s.batches[0]).status == Status::Ok && s.batches[0] != retired);
        NOVA_CHECK(Used(s, kBlade, retired, s.saved.frame) && Used(s, kBlade, s.batches[0], {}));
        for (r::Batch& batch : s.batches) {
            if (batch.serial) {
                NOVA_CHECK(r::Untrack(s.Assets(), batch).status == Status::Ok);
            }
        }
        printf("direct replayRejected=%llu frames=%llu records=%llu\n", static_cast<unsigned long long>(s.values[1]),
               static_cast<unsigned long long>(s.games), static_cast<unsigned long long>(s.values[2]));
        return s.Done();
    }
    if (repeat) {
        NOVA_CHECK(s.Queue(kInputs[s.stage / 2]));
    }
    return true;
}

} // namespace check
