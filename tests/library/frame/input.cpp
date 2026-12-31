#include <nova/frame.hpp>

#include <stdio.h>
#if defined(NOVA_TEST_WORKERS)
#include <thread>
#endif

namespace {
using namespace nova;

#define CHECK(condition)                                                                                              \
    do {                                                                                                              \
        if (!(condition)) {                                                                                           \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                     \
            return false;                                                                                             \
        }                                                                                                             \
    } while (false)

bool Open(RuntimeToken& runtime) {
    const RuntimeConfig config{};
    CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
    CHECK(Start(runtime) == Status::Ok);
    return true;
}

bool Close(RuntimeToken runtime) {
    CHECK(RequestStop(runtime) == Status::Ok);
    CHECK(Pump(runtime) == Status::Ok);
    CHECK(Release(runtime) == Status::Ok);
    return true;
}

struct Results {
    unsigned calls = 0;
    unsigned settlements = 0;
    Status status = Status::Pending;
    uint64_t value = 0;
};

Status Deliver(void* context, RequestToken, uint64_t value) noexcept {
    Results& results = *static_cast<Results*>(context);
    ++results.calls;
    results.value = value;
    return Status::Ok;
}

void Settle(void* context, RequestToken, Status status) noexcept {
    Results& results = *static_cast<Results*>(context);
    ++results.settlements;
    results.status = status;
}

#if defined(NOVA_TEST_WORKERS)
bool CheckWorkers() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    Results results{};
    RequestToken request{};
    CHECK(BeginRequest(runtime, {&results, Deliver, Settle}, request) == Status::Ok);
    Status posted[2]{};
    Status cancelled{};
    Status queued{};
    std::thread first([request, &posted, &cancelled, &queued] {
        uint64_t serial = 0;
        queued = QueueInput(request.runtime, {}, serial);
        cancelled = CancelRequest(request);
        posted[0] = PostCompletion(request, 11);
    });
    std::thread second([request, &posted] { posted[1] = PostCompletion(request, 22); });
    first.join();
    second.join();
    CHECK(cancelled == Status::WrongThread && queued == Status::WrongThread);
    const bool firstWon = posted[0] == Status::Ok;
    CHECK(posted[firstWon ? 1 : 0] == Status::Conflict && posted[firstWon ? 0 : 1] == Status::Ok);
    CHECK(!results.calls && !results.settlements);
    FrameReport report{};
    CHECK(RunHeadlessFrame(runtime, {10}, {}, report) == Status::Ok);
    CHECK(results.calls == 1 && results.settlements == 1 && results.status == Status::Ok);
    CHECK(results.value == (firstWon ? 11u : 22u));
    FrameToken token{};
    CHECK(BeginFrame(runtime, {11}, token) == Status::Ok);
    Status inspected{};
    std::thread observer([token, &inspected] { inspected = ValidateFrame(token.runtime, token); });
    observer.join();
    CHECK(inspected == Status::WrongThread && ValidateFrame(runtime, token) == Status::Ok);
    CHECK(EndFrame(runtime, token, report) == Status::Ok && ValidateFrame(runtime, token) == Status::Stale);
    CHECK(Close(runtime));
    CHECK(Open(runtime));
    Status late{};
    std::thread after([request, &late] { late = PostCompletion(request, 33); });
    after.join();
    CHECK(late == Status::Stale && results.calls == 1 && results.settlements == 1);
    CHECK(Close(runtime));
    printf("Two worker posts: one accepted, one conflict, owner delivered once, stale post rejected\n");
    return true;
}
#else
struct Routes {
    FrameToken frame{};
    uint64_t elapsed = 0;
    unsigned calls = 0;
    unsigned ui = 0;
    unsigned game = 0;
    unsigned injected = 0;
    uint32_t gameCode = 0;
    InputEdge lastUi{};
    InputEdge lastGame{};
    Status nested = Status::Ok;
};

bool Ui(void* context, const InputEdge& edge) noexcept {
    Routes& routes = *static_cast<Routes*>(context);
    ++routes.ui;
    routes.lastUi = edge;
    routes.nested = RouteInput(routes.frame, {});
    return edge.code == 63;
}

void OnInput(void* context, const InputEdge& edge) noexcept {
    Routes& routes = *static_cast<Routes*>(context);
    ++routes.game;
    routes.lastGame = edge;
    routes.gameCode = edge.code;
    if (edge.injected) {
        ++routes.injected;
    }
}

Status Route(void* context, const FrameView& view) noexcept {
    Routes& routes = *static_cast<Routes*>(context);
    ++routes.calls;
    routes.frame = view.token;
    routes.elapsed = view.elapsedNs;
    InputState state{};
    if (ValidateFrame(view.token.runtime, view.token) != Status::Ok ||
        ValidateFrame(view.token.runtime, {view.token.runtime, view.token.frameId - 1}) != Status::Stale ||
        QueryInput(view.token.runtime, state) != Status::Ok ||
        RouteInput(view.token, {context, Ui, OnInput}) != Status::Ok ||
        RouteInput(view.token, {context, Ui, OnInput}) != Status::Conflict) {
        return Status::Failed;
    }
    return Status::Ok;
}

bool Receipt(RuntimeToken runtime, uint64_t serial, uint64_t frameId, InputResult result) {
    InputReceipt receipt{};
    CHECK(TakeInputReceipt(runtime, receipt) == Status::Ok);
    CHECK(receipt.serial == serial && receipt.frame.frameId == frameId && receipt.result == result);
    CHECK(!frameId || receipt.frame.runtime == runtime);
    return true;
}

bool CheckInput() {
    RuntimeToken runtime{};
    const RuntimeConfig config{};
    CHECK(RuntimeVersion() == kRuntimeVersion);
    CHECK(CreateRuntime(1, sizeof(config), &config, runtime) == Status::Incompatible);
    CHECK(runtime == RuntimeToken{});
    CHECK(Open(runtime));
    Routes routes{};
    const FrameWork work{&routes, Route};
    FrameReport report{};
    InputState state{};
    InputReceipt receipt{};
    uint64_t key = 0;
    uint64_t pointer = 0;
    CHECK(QueryInput(runtime, state) == Status::Ok && !state.focused);
    const uint64_t old = state.generation;
    CHECK(QueueInput(runtime, {old, InputKind::Press, 63}, key) == Status::Unavailable);
    CHECK(SetFocus(runtime, true) == Status::Ok);
    CHECK(QueueInput(runtime, {old, InputKind::Press, 64}, key) == Status::Invalid);
    CHECK(QueueInput(runtime, {old, InputKind::Press, 63}, key) == Status::Ok);
    CHECK(QueueInput(runtime, {old, InputKind::Capture, 0, true}, pointer) == Status::Ok);
    CHECK(key && pointer > key);
    CHECK(RunHeadlessFrame(runtime, {100, false}, work, report) == Status::Unavailable);
    CHECK(!routes.calls && TakeInputReceipt(runtime, receipt) == Status::Pending);
    CHECK(RunHeadlessFrame(runtime, {10}, work, report) == Status::Ok);
    CHECK(routes.calls == 1 && routes.ui == 2 && routes.game == 1 && routes.injected == 1);
    CHECK(routes.nested == Status::Reentrant && routes.gameCode == 0 && routes.frame.frameId == 1);
    CHECK(!routes.lastUi.hasPosition && !routes.lastGame.hasPosition);
    CHECK(Receipt(runtime, key, 1, InputResult::Ui) && Receipt(runtime, pointer, 1, InputResult::Game));
    CHECK(QueryInput(runtime, state) == Status::Ok && state.pressed == (uint64_t{1} << 63) && state.captured == 1);

    CHECK(QueueInput(runtime, {old, InputKind::Press, 2}, key) == Status::Ok);
    CHECK(QueueInput(runtime, {old, InputKind::Capture, 7, true}, pointer) == Status::Ok);
    CHECK(SetFocus(runtime, false) == Status::Ok);
    CHECK(QueryInput(runtime, state) == Status::Ok && !state.focused && !state.pressed && !state.captured);
    CHECK(state.generation == old + 1);
    CHECK(Receipt(runtime, key, 0, InputResult::Cancelled) && Receipt(runtime, pointer, 0, InputResult::Cancelled));
    CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 1, true}, key) == Status::Unavailable);
    CHECK(SetFocus(runtime, true) == Status::Ok);
    CHECK(QueueInput(runtime, {old, InputKind::Press, 1}, key) == Status::Stale);
    CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 1}, key) == Status::Ok);
    CHECK(SetSuspended(runtime, true) == Status::Ok);
    CHECK(Receipt(runtime, key, 0, InputResult::Cancelled));
    CHECK(RunHeadlessFrame(runtime, {200}, work, report) == Status::Unavailable);
    CHECK(SetSuspended(runtime, false) == Status::Ok);
    CHECK(QueryInput(runtime, state) == Status::Ok && !state.focused && !state.suspended);
    CHECK(SetFocus(runtime, true) == Status::Ok);
    CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 2}, key) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {9}, work, report) == Status::Invalid);
    CHECK(RunHeadlessFrame(runtime, {100000}, work, report) == Status::Ok);
    CHECK(routes.elapsed == 0 && routes.gameCode == 2 && routes.ui == 3 && routes.game == 2);
    CHECK(!routes.lastGame.hasPosition && routes.lastGame.x == 0 && routes.lastGame.y == 0);
    CHECK(Receipt(runtime, key, 2, InputResult::Game));
    CHECK(RunHeadlessFrame(runtime, {100007}, work, report) == Status::Ok);
    CHECK(routes.elapsed == 7 && routes.game == 2 && TakeInputReceipt(runtime, receipt) == Status::Pending);
    CHECK(Close(runtime));
    printf("Input: unavailable then UI/game once, cancelled old edges, resume elapsedNs=0/7\n");
    return true;
}

bool CheckPositions() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    CHECK(SetFocus(runtime, true) == Status::Ok);
    InputState state{};
    CHECK(QueryInput(runtime, state) == Status::Ok);
    Routes routes{};
    const FrameWork work{&routes, Route};
    FrameReport report{};
    uint64_t pointer = 0;
    uint64_t ui = 0;
    InputEdge edge{state.generation, InputKind::Capture, 3, false, 0, 0, true};
    CHECK(QueueInput(runtime, edge, pointer) == Status::Ok);
    edge.x = 1919;
    edge.y = 1079;
    CHECK(RunHeadlessFrame(runtime, {1, false}, work, report) == Status::Unavailable);
    CHECK(RunHeadlessFrame(runtime, {1}, work, report) == Status::Ok);
    CHECK(routes.lastUi.hasPosition && routes.lastUi.x == 0 && routes.lastUi.y == 0);
    CHECK(routes.lastGame.hasPosition && routes.lastGame.x == 0 && routes.lastGame.y == 0);
    CHECK(Receipt(runtime, pointer, 1, InputResult::Game));

    // The same generation, code, kind and capture mask can refer to a different location.
    CHECK(QueueInput(runtime, edge, pointer) == Status::Ok);
    CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 63, true, -17, 90000, true}, ui) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {2}, work, report) == Status::Ok);
    CHECK(routes.ui == 3 && routes.game == 2);
    CHECK(routes.lastGame.hasPosition && routes.lastGame.x == 1919 && routes.lastGame.y == 1079);
    CHECK(routes.lastUi.hasPosition && routes.lastUi.x == -17 && routes.lastUi.y == 90000);
    CHECK(routes.lastUi.injected && !routes.lastGame.injected);
    CHECK(Receipt(runtime, pointer, 2, InputResult::Game) && Receipt(runtime, ui, 2, InputResult::Ui));

    edge = {state.generation, InputKind::Uncapture, 3, false, INT32_MAX, INT32_MIN, true};
    CHECK(QueueInput(runtime, edge, pointer) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {3}, work, report) == Status::Ok);
    CHECK(routes.lastGame.hasPosition && routes.lastGame.x == INT32_MAX && routes.lastGame.y == INT32_MIN);
    CHECK(QueryInput(runtime, state) == Status::Ok && state.captured == 0);
    CHECK(Receipt(runtime, pointer, 3, InputResult::Game));
    CHECK(Close(runtime));
    printf("Positions: origin, distinct captures, UI consumption and signed out-of-bounds release preserved\n");
    return true;
}

bool CheckFocusClock() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    Routes routes{};
    const FrameWork work{&routes, Route};
    FrameReport report{};
    // Headless frames can precede the first logical focus notification.
    CHECK(RunHeadlessFrame(runtime, {100}, work, report) == Status::Ok && routes.elapsed == 0);
    CHECK(ValidateFrame(runtime, report.token) == Status::Stale);
    CHECK(SetFocus(runtime, true) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {107}, work, report) == Status::Ok && routes.elapsed == 7);
    InputState state{};
    CHECK(QueryInput(runtime, state) == Status::Ok);
    uint64_t cancelled = 0;
    CHECK(QueueInput(runtime, {state.generation, InputKind::Capture, 2}, cancelled) == Status::Ok);
    CHECK(SetFocus(runtime, false) == Status::Ok && SetFocus(runtime, false) == Status::Ok);

    // A host may stop issuing opportunities while unfocused without suspending.
    // Neither maintenance nor a rejected opportunity consumes the reset or input.
    Results completion{};
    RequestToken request{};
    CHECK(BeginRequest(runtime, {&completion, Deliver, Settle}, request) == Status::Ok);
    CHECK(PostCompletion(request, 55) == Status::Ok);
    CHECK(SetFocus(runtime, true) == Status::Ok);
    CHECK(QueryInput(runtime, state) == Status::Ok && state.generation == 2 && !state.captured);
    uint64_t accepted = 0;
    CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 4}, accepted) == Status::Ok);
    CHECK(Pump(runtime) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {500, false}, work, report) == Status::Unavailable);
    CHECK(RunHeadlessFrame(runtime, {106}, work, report) == Status::Invalid);
    CHECK(routes.calls == 2 && !completion.calls && !completion.settlements);
    CHECK(RunHeadlessFrame(runtime, {10000000007ull}, work, report) == Status::Ok);
    CHECK(routes.elapsed == 0 && routes.frame.frameId == 3);
    CHECK(routes.game == 1 && routes.gameCode == 4);
    CHECK(Receipt(runtime, cancelled, 0, InputResult::Cancelled) && Receipt(runtime, accepted, 3, InputResult::Game));
    CHECK(completion.calls == 1 && completion.settlements == 1 && completion.value == 55);
    CHECK(SetFocus(runtime, true) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {10000000016ull}, work, report) == Status::Ok && routes.elapsed == 9);
    CHECK(routes.game == 1 && completion.calls == 1 && completion.settlements == 1);
    CHECK(Close(runtime));
    return true;
}

bool CheckActiveFrame() {
    RuntimeToken first{};
    RuntimeToken second{};
    CHECK(Open(first) && Open(second));
    FrameToken a{};
    FrameToken b{};
    CHECK(ValidateFrame(first, {first, 0}) == Status::Stale);
    CHECK(BeginFrame(first, {1}, a) == Status::Ok && BeginFrame(second, {1}, b) == Status::Ok);
    CHECK(a.frameId == b.frameId && ValidateFrame(first, b) == Status::Stale);
    CHECK(ValidateFrame(second, a) == Status::Stale && ValidateFrame(first, {first, a.frameId + 1}) == Status::Stale);
    CHECK(ValidateFrame(first, a) == Status::Ok && ValidateFrame(second, b) == Status::Ok);
    const auto submit = [](void*, FrameToken token) noexcept { return ValidateFrame(token.runtime, token); };
    CHECK(DispatchFrame(first, a, {nullptr, nullptr, submit}) == Status::Ok);
    FrameReport report{};
    CHECK(EndFrame(first, a, report) == Status::Ok && report.submitted);
    CHECK(ValidateFrame(first, a) == Status::Stale && ValidateFrame(second, b) == Status::Ok);
    CHECK(EndFrame(second, b, report) == Status::Ok);
    CHECK(Close(first) && Open(first));
    FrameToken next{};
    CHECK(BeginFrame(first, {1}, next) == Status::Ok && next.frameId == a.frameId);
    CHECK(next.runtime.id == a.runtime.id && next.runtime.generation != a.runtime.generation);
    CHECK(ValidateFrame(a.runtime, a) == Status::Stale && ValidateFrame(first, a) == Status::Stale);
    CHECK(ValidateFrame(first, next) == Status::Ok && EndFrame(first, next, report) == Status::Ok);
    CHECK(Close(first) && Close(second));
    return true;
}

Status FailAfterRouting(void* context, const FrameView& view) noexcept {
    return Route(context, view) == Status::Ok ? Status::Failed : Status::Invalid;
}

bool CheckFailedFrame() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    CHECK(SetFocus(runtime, true) == Status::Ok);
    InputState state{};
    CHECK(QueryInput(runtime, state) == Status::Ok);
    uint64_t serial = 0;
    CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 5}, serial) == Status::Ok);
    FrameToken token{};
    Routes routes{};
    FrameReport report{};
    CHECK(BeginFrame(runtime, {5, false}, token) == Status::Unavailable && !token.frameId);
    CHECK(BeginFrame(runtime, {7}, token) == Status::Ok && token.frameId == 1);
    CHECK(DispatchFrame(runtime, token, {&routes, FailAfterRouting}) == Status::Failed);
    CHECK(EndFrame(runtime, token, report) == Status::Failed && report.entered && report.closed);
    CHECK(EndFrame(runtime, token, report) == Status::Stale);
    CHECK(Receipt(runtime, serial, 1, InputResult::Game));
    InputReceipt receipt{};
    CHECK(TakeInputReceipt(runtime, receipt) == Status::Pending);
    CHECK(Close(runtime) && routes.calls == 1 && routes.game == 1 && routes.gameCode == 5);
    printf("Failed frame: one key delivered after rejected begin, duplicate end rejected, no replay\n");
    return true;
}

struct Peers {
    RuntimeToken b{};
    RuntimeToken c{};
    FrameToken aFrame{};
    FrameToken bFrame{};
    Routes aRoutes{};
    Routes bRoutes{};
    Status nested = Status::Pending;
    Status borrowed = Status::Pending;
    Status own = Status::Pending;
    Status ended = Status::Pending;
    Status released = Status::Pending;
    unsigned submits = 0;
};

Status BorrowOuterInput(void* context, const FrameView&) noexcept {
    Peers& peers = *static_cast<Peers*>(context);
    peers.borrowed = RouteInput(peers.aFrame, {&peers.bRoutes, nullptr, OnInput});
    return Status::Ok;
}

Status TryPeerFrame(void* context, const FrameView& view) noexcept {
    Peers& peers = *static_cast<Peers*>(context);
    peers.aFrame = view.token;
    FrameReport report{};
    peers.nested = RunHeadlessFrame(peers.b, {1}, {context, BorrowOuterInput}, report);
    peers.own = RouteInput(view.token, {&peers.aRoutes, nullptr, OnInput});
    return Status::Ok;
}

Status TryPeerCleanup(void* context, const FrameView&) noexcept {
    Peers& peers = *static_cast<Peers*>(context);
    FrameReport report{};
    peers.ended = EndFrame(peers.b, peers.bFrame, report);
    peers.released = Release(peers.c);
    return Status::Ok;
}

Status SubmitPeer(void* context, FrameToken) noexcept {
    ++static_cast<Peers*>(context)->submits;
    return Status::Ok;
}

bool CheckPeerReentry() {
    RuntimeToken a{};
    Peers peers{};
    CHECK(Open(a) && Open(peers.b) && Open(peers.c));
    CHECK(RequestStop(peers.c) == Status::Ok && Pump(peers.c) == Status::Ok);
    RuntimeInfo info{};
    CHECK(QueryRuntime(peers.c, info) == Status::Ok && info.state == RuntimeState::Stopped);
    CHECK(SetFocus(a, true) == Status::Ok);
    InputState state{};
    uint64_t serial = 0;
    CHECK(QueryInput(a, state) == Status::Ok);
    CHECK(QueueInput(a, {state.generation, InputKind::Press, 12}, serial) == Status::Ok);
    FrameReport report{};
    CHECK(RunHeadlessFrame(a, {1}, {&peers, TryPeerFrame}, report) == Status::Ok && report.closed);
    CHECK(Receipt(a, serial, 1, InputResult::Game));
    InputReceipt extra{};
    CHECK(TakeInputReceipt(a, extra) == Status::Pending);

    // Run all three attempts before checking the statuses so one failed run
    // captures both input ownership and premature submission/release.
    CHECK(BeginFrame(peers.b, {2}, peers.bFrame) == Status::Ok);
    CHECK(DispatchFrame(peers.b, peers.bFrame, {&peers, nullptr, SubmitPeer}) == Status::Ok);
    CHECK(RunHeadlessFrame(a, {3}, {&peers, TryPeerCleanup}, report) == Status::Ok && report.closed);
    printf("Cross-runtime: B.frame=%u B.route(A)=%u A.route(A)=%u A.keys=%u B.keys=%u "
           "B.end=%u B.submits=%u C.release=%u expectedReentrant=%u\n",
           static_cast<unsigned>(peers.nested), static_cast<unsigned>(peers.borrowed),
           static_cast<unsigned>(peers.own), peers.aRoutes.game, peers.bRoutes.game,
           static_cast<unsigned>(peers.ended), peers.submits, static_cast<unsigned>(peers.released),
           static_cast<unsigned>(Status::Reentrant));
    CHECK(peers.nested == Status::Reentrant && peers.borrowed == Status::Pending);
    CHECK(peers.own == Status::Ok && peers.aRoutes.game == 1 && peers.aRoutes.gameCode == 12 && !peers.bRoutes.game);
    CHECK(peers.ended == Status::Reentrant && !peers.submits && peers.released == Status::Reentrant);
    CHECK(peers.bFrame.frameId == 1);
    CHECK(EndFrame(peers.b, peers.bFrame, report) == Status::Ok && report.closed && report.submitted);
    CHECK(peers.submits == 1 && Release(peers.c) == Status::Ok);
    CHECK(RunHeadlessFrame(peers.b, {4}, {}, report) == Status::Ok && report.token.frameId == 2);
    CHECK(Close(peers.b) && Close(a));
    return true;
}

bool CheckCapacity() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    CHECK(SetFocus(runtime, true) == Status::Ok);
    InputState state{};
    CHECK(QueryInput(runtime, state) == Status::Ok);
    uint64_t serial[kInputCapacity]{};
    uint64_t extra = 0;
    for (uint32_t i = 0; i < kInputCapacity; ++i) {
        CHECK(QueueInput(runtime, {state.generation, InputKind::Press, i % 64}, serial[i]) == Status::Ok);
    }
    const InputEdge edge{state.generation, InputKind::Release, 0};
    CHECK(QueueInput(runtime, edge, extra) == Status::Capacity);
    FrameReport report{};
    CHECK(RunHeadlessFrame(runtime, {1}, {}, report) == Status::Ok);
    CHECK(QueueInput(runtime, edge, extra) == Status::Capacity);
    CHECK(Receipt(runtime, serial[0], 1, InputResult::Ignored));
    CHECK(QueueInput(runtime, edge, extra) == Status::Ok && extra > serial[kInputCapacity - 1]);
    CHECK(RunHeadlessFrame(runtime, {2}, {}, report) == Status::Ok);
    for (uint32_t i = 1; i < kInputCapacity; ++i) {
        CHECK(Receipt(runtime, serial[i], 1, InputResult::Ignored));
    }
    CHECK(Receipt(runtime, extra, 2, InputResult::Ignored));
    Results results{};
    RequestToken pending[kRequestCapacity]{};
    const CompletionSink sink{&results, Deliver, Settle};
    for (uint32_t i = 0; i < kRequestCapacity; ++i) {
        CHECK(BeginRequest(runtime, sink, pending[i]) == Status::Ok);
    }
    RequestToken replacement{};
    CHECK(BeginRequest(runtime, sink, replacement) == Status::Capacity);
    CHECK(CancelRequest(pending[0]) == Status::Ok);
    CHECK(BeginRequest(runtime, sink, replacement) == Status::Ok && replacement != pending[0]);
    CHECK(PostCompletion(pending[0], 3) == Status::Stale);
    CHECK(PostCompletion(replacement, 4) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {3}, {}, report) == Status::Ok);
    CHECK(results.calls == 1 && results.value == 4 && results.settlements == 2);
    CHECK(Close(runtime));
    CHECK(results.calls == 1 && results.settlements == kRequestCapacity + 1 && results.status == Status::Cancelled);
    printf("Capacity: %u inputs/receipts, %u requests, recovered after draining/cancelling\n",
           kInputCapacity, kRequestCapacity);
    return true;
}

struct Order {
    RequestToken deferred{};
    uint64_t sequence[6]{};
    unsigned count = 0;
    unsigned settlements = 0;
};

Status Record(void* context, RequestToken, uint64_t value) noexcept {
    Order& order = *static_cast<Order*>(context);
    if (order.count >= 6) {
        return Status::Capacity;
    }
    order.sequence[order.count++] = value;
    return value == 2 ? PostCompletion(order.deferred, 4) : Status::Ok;
}

void Count(void* context, RequestToken, Status status) noexcept {
    if (status == Status::Ok) {
        ++static_cast<Order*>(context)->settlements;
    }
}

Status MarkGame(void* context, const FrameView&) noexcept {
    return Record(context, {}, 0);
}

bool CheckCutoff() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    Order order{};
    const CompletionSink sink{&order, Record, Count};
    const FrameWork work{&order, MarkGame};
    RequestToken first{};
    RequestToken second{};
    RequestToken afterBegin{};
    CHECK(BeginRequest(runtime, sink, first) == Status::Ok);
    CHECK(BeginRequest(runtime, sink, second) == Status::Ok);
    CHECK(BeginRequest(runtime, sink, afterBegin) == Status::Ok);
    CHECK(BeginRequest(runtime, sink, order.deferred) == Status::Ok);
    CHECK(PostCompletion(second, 2) == Status::Ok);
    CHECK(PostCompletion(first, 1) == Status::Ok);
    CHECK(PostCompletion(first, 77) == Status::Conflict);
    CHECK(Pump(runtime) == Status::Ok && !order.count && !order.settlements);
    FrameToken token{};
    FrameReport report{};
    CHECK(BeginFrame(runtime, {10}, token) == Status::Ok);
    CHECK(PostCompletion(afterBegin, 3) == Status::Ok);
    CHECK(DispatchFrame(runtime, token, work) == Status::Ok);
    CHECK(EndFrame(runtime, token, report) == Status::Ok);
    CHECK(order.count == 3 && order.settlements == 2 && order.sequence[0] == 2 &&
          order.sequence[1] == 1 && order.sequence[2] == 0);
    CHECK(RunHeadlessFrame(runtime, {20}, work, report) == Status::Ok);
    CHECK(order.count == 6 && order.settlements == 4 && order.sequence[3] == 3 &&
          order.sequence[4] == 4 && order.sequence[5] == 0);
    CHECK(Close(runtime));
    printf("Completion order: 2 1 game / 3 4 game, deferred posts after begin and inside callback\n");
    return true;
}

bool Dead(void*, RequestToken) noexcept {
    return false;
}

void StopOnSettle(void* context, RequestToken token, Status status) noexcept {
    Settle(context, token, status);
    if (RequestStop(token.runtime) != Status::Ok) {
        static_cast<Results*>(context)->status = Status::Failed;
    }
}

bool CheckStopOnSettle() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    Results results{};
    RequestToken request{};
    CHECK(BeginRequest(runtime, {&results, Deliver, StopOnSettle}, request) == Status::Ok);
    CHECK(CancelRequest(request) == Status::Ok);
    CHECK(results.status == Status::Cancelled && results.settlements == 1 && !results.calls);
    RuntimeInfo info{};
    CHECK(QueryRuntime(runtime, info) == Status::Ok && info.stopRequested);
    if (info.state != RuntimeState::Stopping) {
        printf("After CancelRequest: stopRequested=1 state=%u expected=%u\n", static_cast<unsigned>(info.state),
               static_cast<unsigned>(RuntimeState::Stopping));
        return false;
    }
    FrameToken token{};
    CHECK(BeginFrame(runtime, {1}, token) == Status::Conflict && !token.frameId);
    const Status duringStop = CancelRequest(request);
    CHECK(Pump(runtime) == Status::Ok);
    CHECK(QueryRuntime(runtime, info) == Status::Ok && info.state == RuntimeState::Stopped);
    const Status afterStop = CancelRequest(request);
    CHECK(Release(runtime) == Status::Ok && results.settlements == 1 && !results.calls);
    if (duringStop != Status::Stale || afterStop != Status::Stale) {
        printf("Repeated CancelRequest for settled ticket: stopping=%u stopped=%u expected=%u\n",
               static_cast<unsigned>(duringStop), static_cast<unsigned>(afterStop),
               static_cast<unsigned>(Status::Stale));
        return false;
    }
    printf("RequestStop during synchronous cancellation: begin refused, settled once, repeats stale through stop\n");
    return true;
}

bool CheckCancellation() {
    RuntimeToken runtime{};
    CHECK(Open(runtime));
    Results cancelled{};
    Results dead{};
    RequestToken old{};
    RequestToken stale{};
    CHECK(BeginRequest(runtime, {&cancelled, Deliver, Settle}, old) == Status::Ok);
    CHECK(BeginRequest(runtime, {&dead, Deliver, Settle, Dead}, stale) == Status::Ok);
    CHECK(PostCompletion(old, 1) == Status::Ok && PostCompletion(stale, 2) == Status::Ok);
    CHECK(CancelRequest(old) == Status::Ok && CancelRequest(old) == Status::Stale);
    CHECK(cancelled.status == Status::Cancelled && cancelled.settlements == 1);
    FrameReport report{};
    CHECK(RunHeadlessFrame(runtime, {10}, {}, report) == Status::Ok);
    CHECK(!dead.calls && dead.settlements == 1 && dead.status == Status::Stale);
    CHECK(Close(runtime) && Open(runtime));
    Results fresh{};
    RequestToken next{};
    CHECK(BeginRequest(runtime, {&fresh, Deliver, Settle}, next) == Status::Ok);
    CHECK(next.runtime.id == old.runtime.id && next.runtime.generation != old.runtime.generation);
    CHECK(PostCompletion(old, 1) == Status::Stale && PostCompletion(old, 2) == Status::Stale);
    CHECK(!cancelled.calls && cancelled.settlements == 1 && !fresh.calls && !fresh.settlements);
    CHECK(PostCompletion(next, 3) == Status::Ok);
    CHECK(RunHeadlessFrame(runtime, {5}, {}, report) == Status::Ok);
    CHECK(fresh.calls == 1 && fresh.value == 3 && fresh.settlements == 1 && fresh.status == Status::Ok);
    CHECK(Close(runtime));
    printf("Cancelled and dead targets each settled once, stale generation rejected twice, new request delivered\n");
    return true;
}
#endif
} // namespace

int main() {
#if defined(NOVA_TEST_WORKERS)
    return CheckWorkers() ? 0 : 1;
#else
    const bool passed = CheckInput() && CheckPositions() && CheckFocusClock() && CheckActiveFrame() &&
                        CheckFailedFrame() && CheckCapacity() && CheckCutoff() && CheckCancellation() &&
                        CheckStopOnSettle() && CheckPeerReentry();
    return passed ? 0 : 1;
#endif
}
