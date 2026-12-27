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
    Status nested = Status::Ok;
};

bool Ui(void* context, const InputEdge& edge) noexcept {
    Routes& routes = *static_cast<Routes*>(context);
    ++routes.ui;
    routes.nested = RouteInput(routes.frame, {});
    return edge.code == 63;
}

void OnInput(void* context, const InputEdge& edge) noexcept {
    Routes& routes = *static_cast<Routes*>(context);
    ++routes.game;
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
    if (QueryInput(view.token.runtime, state) != Status::Ok ||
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
    CHECK(Receipt(runtime, key, 2, InputResult::Game));
    CHECK(RunHeadlessFrame(runtime, {100007}, work, report) == Status::Ok);
    CHECK(routes.elapsed == 7 && routes.game == 2 && TakeInputReceipt(runtime, receipt) == Status::Pending);
    CHECK(Close(runtime));
    printf("Input: unavailable then UI/game once, cancelled old edges, resume elapsedNs=0/7\n");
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
    const bool passed = CheckInput() && CheckFailedFrame() && CheckCapacity() && CheckCutoff() &&
                        CheckCancellation() && CheckStopOnSettle() && CheckPeerReentry();
    return passed ? 0 : 1;
#endif
}
