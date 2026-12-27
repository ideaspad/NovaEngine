#include <nova/frame.hpp>

#include <stdio.h>

namespace {
using namespace nova;

#define CHECK(condition)                                                                                              \
    do {                                                                                                              \
        if (!(condition)) {                                                                                           \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                     \
            return false;                                                                                             \
        }                                                                                                             \
    } while (false)

enum class Mode { Normal, Stop, FailGame, FailSubmit };

// The host retains one input edge until its application is actually entered.
// LBFRAME-02 separately exercises the Runtime input queue and focus changes.
struct HostInput {
    uint32_t pendingKey = 0;
    unsigned consumed = 0;
};

struct Game {
    RuntimeToken runtime{};
    HostInput* input = nullptr;
    Mode mode = Mode::Normal;
    unsigned calls = 0;
    unsigned steps = 0;
    unsigned submits = 0;
    uint64_t elapsed[3]{};
    uint64_t timestamps[3]{};
    uint32_t keys[3]{};
    FrameToken last{};
};

bool InCallback(FrameToken token) {
    RuntimeInfo info{};
    FrameToken other{};
    FrameReport rejected{};
    CHECK(QueryRuntime(token.runtime, info) == Status::Ok && info.state == RuntimeState::InFrame);
    CHECK(BeginFrame(token.runtime, {100}, other) == Status::Reentrant);
    CHECK(EndFrame(token.runtime, token, rejected) == Status::Reentrant);
    CHECK(!rejected.closed);
    CHECK(Pump(token.runtime) == Status::Reentrant);
    CHECK(Release(token.runtime) == Status::Reentrant);
    return true;
}

Status Advance(void* context, const FrameView& view) noexcept {
    Game& game = *static_cast<Game*>(context);
    if (view.token.runtime != game.runtime || view.token.frameId != game.calls + 1 || game.calls >= 3 ||
        !InCallback(view.token) ||
        DispatchFrame(game.runtime, view.token, {context, Advance}) != Status::Reentrant) {
        return Status::Invalid;
    }
    // The game chooses how many steps each opportunity is worth.
    constexpr unsigned kSteps[] = {0, 1, 3};
    game.last = view.token;
    game.elapsed[game.calls] = view.elapsedNs;
    game.timestamps[game.calls] = view.monotonicNs;
    if (game.input && game.input->pendingKey) {
        game.keys[game.calls] = game.input->pendingKey;
        game.input->pendingKey = 0;
        ++game.input->consumed;
    }
    game.steps += kSteps[game.calls];
    ++game.calls;
    if (game.mode == Mode::Stop) {
        return RequestStop(game.runtime);
    }
    return game.mode == Mode::FailGame ? Status::Failed : Status::Ok;
}

Status Submit(void* context, FrameToken token) noexcept {
    Game& game = *static_cast<Game*>(context);
    if (token != game.last || !InCallback(token)) {
        return Status::Invalid;
    }
    ++game.submits;
    return game.mode == Mode::FailSubmit ? Status::Failed : Status::Ok;
}

bool Open(Game& game) {
    const RuntimeConfig config{};
    CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, game.runtime) == Status::Ok);
    CHECK(Start(game.runtime) == Status::Ok);
    return true;
}

bool Close(Game& game, RuntimeState expected) {
    RuntimeInfo info{};
    CHECK(QueryRuntime(game.runtime, info) == Status::Ok && info.state == expected);
    CHECK(RequestStop(game.runtime) == Status::Ok);
    CHECK(Pump(game.runtime) == Status::Ok);
    CHECK(Release(game.runtime) == Status::Ok);
    return true;
}

// A project-owned host explicitly pairs each accepted opportunity.
Status RunCustom(Game& game, FrameOpportunity opportunity, FrameReport& report) {
    FrameToken token{};
    const Status begin = BeginFrame(game.runtime, opportunity, token);
    if (begin != Status::Ok) {
        report = {};
        report.token = token;
        return begin;
    }
    const Status dispatched = DispatchFrame(game.runtime, token, {&game, Advance});
    const Status end = EndFrame(game.runtime, token, report);
    return dispatched == Status::Ok ? end : dispatched;
}

bool CompareHosts() {
    HostInput customInput{};
    HostInput headlessInput{};
    Game custom{};
    Game headless{};
    custom.input = &customInput;
    headless.input = &headlessInput;
    CHECK(Open(custom) && Open(headless));
    FrameReport a{};
    FrameReport b{};
    const FrameWork work{&headless, Advance};
    CHECK(RunHeadlessFrame(headless.runtime, {10}, {&headless, Advance, Submit}, b) == Status::Unsupported);
    CHECK(!b.closed && !headless.calls && !headless.submits);
    const FrameOpportunity opportunities[] = {{100, false}, {10}, {9}, {15}, {25}};
    constexpr Status kResults[] = {Status::Unavailable, Status::Ok, Status::Invalid, Status::Ok, Status::Ok};
    constexpr uint64_t kElapsed[] = {0, 5, 10};
    constexpr uint32_t kKeys[] = {32, 13, 0};
    unsigned accepted = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (kResults[i] != Status::Ok) {
            CHECK(!customInput.pendingKey && !headlessInput.pendingKey);
            customInput.pendingKey = kKeys[accepted];
            headlessInput.pendingKey = kKeys[accepted];
        }
        CHECK(RunCustom(custom, opportunities[i], a) == kResults[i]);
        CHECK(RunHeadlessFrame(headless.runtime, opportunities[i], work, b) == kResults[i]);
        if (kResults[i] != Status::Ok) {
            CHECK(!a.token.frameId && !b.token.frameId && !a.closed && !b.closed);
            CHECK(custom.calls == accepted && headless.calls == accepted);
            CHECK(customInput.pendingKey == kKeys[accepted] && headlessInput.pendingKey == kKeys[accepted]);
            CHECK(customInput.consumed == accepted && headlessInput.consumed == accepted);
            continue;
        }
        CHECK(a.entered && a.closed && !a.submitted && a.firstError == Status::Ok);
        CHECK(b.entered && b.closed && !b.submitted && b.firstError == Status::Ok);
        CHECK(a.token == custom.last && b.token == headless.last && a.token.frameId == b.token.frameId);
        CHECK(custom.elapsed[accepted] == kElapsed[accepted] && headless.elapsed[accepted] == kElapsed[accepted]);
        CHECK(custom.timestamps[accepted] == opportunities[i].monotonicNs);
        CHECK(headless.timestamps[accepted] == opportunities[i].monotonicNs);
        CHECK(custom.keys[accepted] == kKeys[accepted] && headless.keys[accepted] == kKeys[accepted]);
        CHECK(!customInput.pendingKey && !headlessInput.pendingKey);
        ++accepted;
        CHECK(custom.calls == accepted && headless.calls == accepted && custom.steps == headless.steps);
    }
    CHECK(accepted == 3 && custom.steps == 4 && customInput.consumed == 2 && headlessInput.consumed == 2);
    CHECK(Close(custom, RuntimeState::Ready) && Close(headless, RuntimeState::Ready));
    printf("Custom + default: frames=3 each, steps=0/1/3, elapsedNs=0/5/10, rejected=2, host keys=32/13/none\n");
    return true;
}

bool IsolateFrames() {
    Game a{};
    Game b{};
    CHECK(Open(a) && Open(b));
    FrameToken first{};
    FrameToken second{};
    FrameToken unused{};
    FrameReport report{};
    CHECK(BeginFrame(a.runtime, {10}, first) == Status::Ok);
    CHECK(BeginFrame(b.runtime, {10}, second) == Status::Ok);
    CHECK(first.frameId == second.frameId && first.runtime != second.runtime);
    CHECK(BeginFrame(a.runtime, {15}, unused) == Status::Conflict);
    FrameToken altered = first;
    ++altered.runtime.generation;
    CHECK(EndFrame(a.runtime, altered, report) == Status::Stale);
    CHECK(DispatchFrame(a.runtime, second, {&a, Advance}) == Status::Stale);
    CHECK(EndFrame(b.runtime, first, report) == Status::Stale && !report.closed);
    CHECK(DispatchFrame(a.runtime, first, {&a, Advance}) == Status::Ok);
    CHECK(DispatchFrame(a.runtime, first, {&a, Advance}) == Status::Conflict);
    CHECK(EndFrame(a.runtime, first, report) == Status::Ok && report.closed && a.calls == 1);
    FrameReport duplicate{};
    CHECK(EndFrame(a.runtime, first, duplicate) == Status::Stale && !duplicate.closed);
    CHECK(RequestStop(b.runtime) == Status::Ok);
    CHECK(DispatchFrame(b.runtime, second, {&b, Advance, Submit}) == Status::Cancelled);
    CHECK(EndFrame(b.runtime, second, report) == Status::Cancelled && report.closed);
    CHECK(!report.entered && !b.calls && !b.submits && !report.submitted);
    CHECK(Close(a, RuntimeState::Ready) && Close(b, RuntimeState::Stopping));
    Game next{};
    CHECK(Open(next) && next.runtime.id == first.runtime.id && next.runtime.generation != first.runtime.generation);
    CHECK(BeginFrame(next.runtime, {10}, second) == Status::Ok);
    CHECK(EndFrame(next.runtime, first, report) == Status::Stale);
    CHECK(DispatchFrame(next.runtime, second, {&next, Advance}) == Status::Ok);
    CHECK(EndFrame(next.runtime, second, report) == Status::Ok && next.calls == 1);
    CHECK(Close(next, RuntimeState::Ready));
    printf("Cross-instance, stale generation, duplicate begin/dispatch/end and stop before dispatch passed\n");
    return true;
}

bool CheckFailure(Mode mode) {
    Game game{};
    CHECK(Open(game));
    game.mode = mode;
    FrameToken token{};
    FrameReport report{};
    const Status expected = mode == Mode::Stop ? Status::Cancelled : Status::Failed;
    CHECK(BeginFrame(game.runtime, {10}, token) == Status::Ok);
    CHECK(DispatchFrame(game.runtime, token, {&game, Advance, Submit}) ==
          (mode == Mode::FailGame ? Status::Failed : Status::Ok));
    CHECK(EndFrame(game.runtime, token, report) == expected);
    CHECK(report.entered && report.closed && !report.submitted && report.token == token);
    CHECK(report.firstError == expected);
    FrameReport duplicate{};
    CHECK(EndFrame(game.runtime, token, duplicate) == Status::Stale && !duplicate.closed);
    CHECK(game.calls == 1 && game.submits == (mode == Mode::FailSubmit ? 1u : 0u));
    if (mode == Mode::FailSubmit) {
        game.mode = Mode::Normal;
        CHECK(BeginFrame(game.runtime, {15}, token) == Status::Ok && token.frameId == 2);
        CHECK(DispatchFrame(game.runtime, token, {&game, Advance, Submit}) == Status::Ok);
        CHECK(EndFrame(game.runtime, token, report) == Status::Ok && report.submitted);
        CHECK(game.calls == 2 && game.submits == 2 && game.steps == 1);
        CHECK(Close(game, RuntimeState::Ready));
    } else {
        CHECK(Close(game, RuntimeState::Stopping) && game.calls == 1 && !game.submits);
    }
    return true;
}
} // namespace

int main() {
    if (!CompareHosts() || !IsolateFrames() || !CheckFailure(Mode::Stop) ||
        !CheckFailure(Mode::FailGame) || !CheckFailure(Mode::FailSubmit)) {
        return 1;
    }
    printf("Stop during callback, reentry, business failure and submit recovery passed without replay\n");
    return 0;
}
