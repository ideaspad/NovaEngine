#include <nova/runtime.hpp>

#include <nova/frame.hpp>
#include "frame_queues.hpp"

#include <atomic>
#include <stddef.h>

namespace nova {
namespace {

using runtime_detail::Mailbox;
using runtime_detail::Message;

static_assert(sizeof(RuntimeToken) == 8 && offsetof(RuntimeToken, generation) == 4);
static_assert(sizeof(RuntimeConfig) == 2 * sizeof(void*) && offsetof(RuntimeConfig, lifecycle) == sizeof(void*));

struct Instance {
    RuntimeConfig config{};
    RuntimeInfo info{};
    RuntimeFailures failures{};
    FrameMaintenance maintenance{};
    FrameView frame{};
    FrameWork work{};
    FrameReport result{};
    runtime_detail::InputQueue input{};
    uint64_t cutoff = 0;
    bool inGame = false;
    bool inDelivery = false;
    bool inSettle = false;
    bool routing = false;
    bool dispatched = false;
    bool entered = false;
    bool inCallback = false;
    bool cancelled = false;
};

// A frame or destruction boundary may not nest inside a user callback,
// including a callback on a different Runtime on the same host thread.
// No global pointer to an application, Runtime or World is needed.
thread_local uint32_t callbackDepth = 0;

class CallbackScope {
public:
    explicit CallbackScope(Instance& instance) noexcept : instance_(instance), previous_(instance.inCallback) {
        ++callbackDepth;
        instance_.inCallback = true;
    }
    ~CallbackScope() {
        instance_.inCallback = previous_;
        --callbackDepth;
    }
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;

private:
    Instance& instance_;
    bool previous_;
};

// The high half identifies a lifetime and the low half its owner. Release
// publishes a free slot after clearing its private data. Worker posts touch
// only the mailbox, never the host's instance or its ownership stamp.
struct Slot {
    std::atomic<uint64_t> stamp{0};
    Instance instance{};
};

constinit Slot slots[kRuntimeCapacity];

Mailbox& Inbox(const Instance& instance) noexcept {
    return Mailbox::For(instance.info.token.id);
}

void RetainFirst(RuntimeFailures& failures, Failure failure) noexcept {
    if (failures.first.point == FailurePoint::None) {
        failures.first = failure;
    }
}

Status Synchronous(Status status) noexcept {
    return status == Status::Pending ? Status::Invalid : status;
}

void RecordFrameError(Instance& instance, FailurePoint point, Status status, uint64_t request = 0) noexcept {
    RuntimeFailures& failures = instance.failures;
    failures.lastFrame = {point, status, instance.frame.token.frameId, request};
    if (point != FailurePoint::Submit || instance.info.stopRequested) {
        RetainFirst(failures, failures.lastFrame);
        instance.info.stopRequested = true;
        Inbox(instance).Close();
    }
}

void Settle(Instance& instance, const Message& message, Status status) noexcept {
    {
        CallbackScope scope(instance);
        instance.inSettle = true;
        message.sink.settle(message.sink.context, message.request, status);
        instance.inSettle = false;
    }
    // An idle cancellation has no enclosing startup or frame boundary to
    // apply a stop requested by the settlement callback.
    if (!instance.inCallback && instance.info.state == RuntimeState::Ready && instance.info.stopRequested) {
        instance.info.state = RuntimeState::Stopping;
    }
}

Status Deliver(Instance& instance) noexcept {
    Message message{};
    while (!instance.info.stopRequested && Inbox(instance).Take(instance.cutoff, message)) {
        const CompletionSink& sink = message.sink;
        CallbackScope scope(instance);
        const bool live = !sink.alive || sink.alive(sink.context, message.request);
        Status status = Status::Ok;
        if (live && !instance.info.stopRequested) {
            instance.inDelivery = true;
            status = Synchronous(sink.deliver(sink.context, message.request, message.value));
            instance.inDelivery = false;
            if (status != Status::Ok) {
                RecordFrameError(instance, FailurePoint::Delivery, status, message.request.serial);
            }
            Settle(instance, message, status);
        } else {
            Settle(instance, message, live ? Status::Cancelled : Status::Stale);
        }
        if (status != Status::Ok) {
            return status;
        }
    }
    return Status::Ok;
}

uint32_t NewOwner() noexcept {
    static std::atomic<uint32_t> next{1};
    uint32_t value = next.load(std::memory_order_relaxed);
    while (value != 0) {
        if (next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) {
            return value;
        }
    }
    return 0;
}

uint32_t Owner() noexcept {
    // OS thread ids and TLS addresses can be reused after thread exit.
    thread_local const uint32_t owner = NewOwner();
    return owner;
}

Status Resolve(RuntimeToken token, Instance*& out, bool allowCallback = false) noexcept {
    if (!token.id || token.id > kRuntimeCapacity || !token.generation) {
        return Status::Stale;
    }
    Slot& slot = slots[token.id - 1];
    const uint64_t stamp = slot.stamp.load(std::memory_order_acquire);
    const uint32_t owner = static_cast<uint32_t>(stamp);
    if (!owner || (stamp >> 32) != token.generation) {
        return Status::Stale;
    }
    if (owner != Owner()) {
        return Status::WrongThread;
    }
    out = &slot.instance;
    return !allowCallback && out->inCallback ? Status::Reentrant : Status::Ok;
}

Status ResolveBoundary(RuntimeToken token, Instance*& out) noexcept {
    const Status status = Resolve(token, out);
    return status == Status::Ok && callbackDepth ? Status::Reentrant : status;
}

Status Invoke(Instance& instance, Stage stage) noexcept {
    if (!instance.config.lifecycle) {
        return Status::Ok;
    }
    CallbackScope scope(instance);
    return instance.config.lifecycle(instance.config.context, instance.info.token, stage);
}

Status Prepare(Instance& instance, FrameToken frame) noexcept {
    const FrameMaintenance& maintenance = instance.maintenance;
    if (!maintenance.prepare) {
        return Status::Ok;
    }
    CallbackScope scope(instance);
    const Status status = maintenance.prepare(maintenance.context, frame);
    if (instance.info.stopRequested) {
        instance.info.state = RuntimeState::Stopping;
        return Status::Cancelled;
    }
    return status;
}

Status AdvanceStartup(Instance& instance, Stage stage) noexcept {
    RuntimeInfo& info = instance.info;
    const Status result = Invoke(instance, stage);
    if (result != Status::Ok && result != Status::Pending) {
        RetainFirst(instance.failures, {stage == Stage::Start ? FailurePoint::Start : FailurePoint::Poll, result});
        info.firstError = result;
        info.failedStage = stage;
        info.stopRequested = true;
    }
    if (info.stopRequested) {
        info.state = RuntimeState::Stopping;
    } else if (result == Status::Ok) {
        info.state = RuntimeState::Ready;
    }
    return result;
}

void RecordCleanup(Instance& instance, Stage stage, Status result) noexcept {
    if (result == Status::Ok) {
        return;
    }
    RuntimeFailures& failures = instance.failures;
    FailurePoint point = FailurePoint::Cleanup;
    if (stage == Stage::Cancel) {
        failures.cancel = result;
        point = FailurePoint::Cancel;
    } else if (stage == Stage::Drain) {
        point = FailurePoint::Drain;
        if (!failures.drainErrors) {
            failures.drain = result;
        }
        if (failures.drainErrors == UINT32_MAX) {
            failures.drainOverflow = true;
        } else {
            ++failures.drainErrors;
        }
    } else {
        failures.cleanup = result;
    }
    RetainFirst(failures, {point, result});
    RuntimeInfo& info = instance.info;
    if (info.cleanupError != Status::Ok) {
        return;
    }
    info.cleanupError = result;
    if (info.firstError == Status::Ok) {
        info.firstError = result;
        info.failedStage = stage;
    }
}

Status AdvanceStop(Instance& instance) noexcept {
    RuntimeInfo& info = instance.info;
    instance.input.LoseFocus(info.token);
    Inbox(instance).Close();
    Message message{};
    while (Inbox(instance).Take(0, message)) {
        Settle(instance, message, Status::Cancelled);
    }
    if (instance.entered) {
        if (!instance.cancelled) {
            instance.cancelled = true;
            const Status cancel = Invoke(instance, Stage::Cancel);
            if (cancel != Status::Pending) {
                RecordCleanup(instance, Stage::Cancel, cancel);
            }
        }
        const Status drained = Invoke(instance, Stage::Drain);
        if (drained != Status::Ok) {
            if (drained != Status::Pending) {
                RecordCleanup(instance, Stage::Drain, drained);
            }
            return drained;
        }
        const Status cleanup = Invoke(instance, Stage::Cleanup);
        RecordCleanup(instance, Stage::Cleanup, cleanup == Status::Pending ? Status::Invalid : cleanup);
    }
    instance.config = {};
    info.state = RuntimeState::Stopped;
    return info.cleanupError;
}

} // namespace

uint32_t RuntimeVersion() noexcept {
    return kRuntimeVersion;
}

#if defined(NOVA_RUNTIME_TESTS) && NOVA_RUNTIME_TESTS
// Inspect only between operations with no other active threads.
uint32_t InspectRuntimeSlots(uint64_t& reservations) noexcept {
    uint32_t live = 0;
    reservations = 0;
    for (const Slot& slot : slots) {
        const uint64_t stamp = slot.stamp.load(std::memory_order_relaxed);
        reservations += stamp >> 32;
        if (static_cast<uint32_t>(stamp)) {
            ++live;
        } else if (slot.instance.config.context || slot.instance.config.lifecycle || slot.instance.info.token.id) {
            return UINT32_MAX;
        }
    }
    return live;
}
#endif

Status CreateRuntime(uint32_t version, uint32_t bytes, const RuntimeConfig* config, RuntimeToken& out) noexcept {
    out = {};
    if (version != kRuntimeVersion) {
        return Status::Incompatible;
    }
    if (bytes != sizeof(RuntimeConfig) || !config) {
        return Status::Invalid;
    }
    const uint32_t owner = Owner();
    if (!owner) {
        return Status::Capacity;
    }
    for (uint32_t i = 0; i < kRuntimeCapacity; ++i) {
        Slot& slot = slots[i];
        uint64_t stamp = slot.stamp.load(std::memory_order_relaxed);
        if (static_cast<uint32_t>(stamp) || (stamp >> 32) == UINT32_MAX) {
            continue;
        }
        const uint32_t generation = static_cast<uint32_t>(stamp >> 32) + 1;
        const uint64_t claimed = (static_cast<uint64_t>(generation) << 32) | owner;
        if (slot.stamp.compare_exchange_strong(stamp, claimed, std::memory_order_acquire)) {
            slot.instance.config = *config;
            slot.instance.input.state.generation = 1;
            out = {i + 1, generation};
            slot.instance.info.token = out;
            slot.instance.failures.token = out;
            Inbox(slot.instance).Open();
            return Status::Ok;
        }
    }
    return Status::Capacity;
}

Status Start(RuntimeToken token) noexcept {
    Instance* instance = nullptr;
    const Status result = Resolve(token, instance);
    if (result != Status::Ok) {
        return result;
    }
    if (instance->info.state != RuntimeState::Created) {
        return Status::Conflict;
    }
    instance->info.state = RuntimeState::Starting;
    instance->entered = true;
    return AdvanceStartup(*instance, Stage::Start);
}

Status Pump(RuntimeToken token) noexcept {
    Instance* instance = nullptr;
    const Status result = ResolveBoundary(token, instance);
    if (result != Status::Ok) {
        return result;
    }
    switch (instance->info.state) {
        case RuntimeState::Starting:
            return AdvanceStartup(*instance, Stage::Poll);
        case RuntimeState::Stopping:
            return AdvanceStop(*instance);
        case RuntimeState::Ready:
            return Prepare(*instance, {token, 0});
        case RuntimeState::Stopped:
            return Status::Ok;
        default:
            return Status::Conflict;
    }
}

Status QueryRuntime(RuntimeToken token, RuntimeInfo& out) noexcept {
    Instance* instance = nullptr;
    const Status result = Resolve(token, instance, true);
    out = result == Status::Ok ? instance->info : RuntimeInfo{};
    out.token = token;
    return result;
}

Status QueryFailures(RuntimeToken token, uint32_t version, uint32_t bytes, RuntimeFailures* out) noexcept {
    if (version != kFailureVersion) {
        return Status::Incompatible;
    }
    if (!out || bytes != sizeof(RuntimeFailures)) {
        return Status::Invalid;
    }
    Instance* instance = nullptr;
    const Status status = Resolve(token, instance, true);
    if (status == Status::Ok) {
        *out = instance->failures;
    }
    return status;
}

Status RequestStop(RuntimeToken token) noexcept {
    Instance* instance = nullptr;
    const Status result = Resolve(token, instance, true);
    if (result != Status::Ok) {
        return result;
    }
    RuntimeInfo& info = instance->info;
    info.stopRequested = true;
    Inbox(*instance).Close();
    if (!instance->inCallback && info.state != RuntimeState::Stopped && info.state != RuntimeState::InFrame) {
        info.state = RuntimeState::Stopping;
    }
    return Status::Ok;
}

Status Release(RuntimeToken token) noexcept {
    Instance* instance = nullptr;
    const Status result = ResolveBoundary(token, instance);
    if (result != Status::Ok) {
        return result;
    }
    if (instance->info.state != RuntimeState::Stopped) {
        return Status::Pending;
    }
    *instance = {};
    slots[token.id - 1].stamp.store(static_cast<uint64_t>(token.generation) << 32, std::memory_order_release);
    return Status::Ok;
}

Status BindMaintenance(RuntimeToken runtime, uint32_t version, uint32_t bytes,
                       const FrameMaintenance* maintenance) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveBoundary(runtime, instance);
    if (status != Status::Ok) {
        return status;
    }
    if (version != kMaintenanceVersion) {
        return Status::Incompatible;
    }
    if (bytes != sizeof(FrameMaintenance) || !maintenance || !maintenance->prepare || !maintenance->publish) {
        return Status::Invalid;
    }
    if (instance->info.state != RuntimeState::Ready || instance->maintenance.prepare) {
        return Status::Conflict;
    }
    instance->maintenance = *maintenance;
    return Status::Ok;
}

Status BeginFrame(RuntimeToken runtime, FrameOpportunity opportunity, FrameToken& out) noexcept {
    out = {};
    Instance* instance = nullptr;
    const Status status = ResolveBoundary(runtime, instance);
    if (status != Status::Ok) {
        return status;
    }
    if (instance->info.state != RuntimeState::Ready) {
        return Status::Conflict;
    }
    if (!opportunity.available || instance->input.state.suspended) {
        return Status::Unavailable;
    }
    FrameView& frame = instance->frame;
    const uint64_t previous = frame.token.frameId;
    if (previous == UINT64_MAX) {
        return Status::Capacity;
    }
    if (opportunity.monotonicNs < frame.monotonicNs) {
        return Status::Invalid;
    }
    // Keep the cut local until the opportunity is accepted. Messages posted
    // during preparation or publication belong to a subsequent frame.
    const uint64_t cutoff = Inbox(*instance).Cutoff();
    const FrameToken next{runtime, previous + 1};
    const Status prepared = Prepare(*instance, next);
    if (prepared != Status::Ok && prepared != Status::Pending) {
        return prepared;
    }
    const uint64_t elapsed = previous && !instance->input.resetClock ? opportunity.monotonicNs - frame.monotonicNs : 0;
    instance->input.resetClock = false;
    instance->cutoff = cutoff;
    frame = {next, opportunity.monotonicNs, elapsed};
    instance->failures.lastFrame = {};
    instance->result = {next};
    instance->dispatched = false;
    instance->info.state = RuntimeState::InFrame;
    if (instance->maintenance.publish) {
        CallbackScope scope(*instance);
        instance->maintenance.publish(instance->maintenance.context, next);
    }
    out = next;
    return Status::Ok;
}

namespace {
Status ResolveFrame(RuntimeToken runtime, FrameToken token, Instance*& instance, bool boundary = true) noexcept {
    const Status status = boundary ? ResolveBoundary(runtime, instance) : Resolve(runtime, instance, true);
    if (status != Status::Ok) {
        return status;
    }
    if (instance->info.state != RuntimeState::InFrame || instance->frame.token != token) {
        return Status::Stale;
    }
    return Status::Ok;
}
} // namespace

Status ValidateFrame(RuntimeToken runtime, FrameToken token) noexcept {
    Instance* instance = nullptr;
    return ResolveFrame(runtime, token, instance, false);
}

Status DispatchFrame(RuntimeToken runtime, FrameToken token, FrameWork work) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveFrame(runtime, token, instance);
    if (status != Status::Ok) {
        return status;
    }
    if (instance->dispatched) {
        return Status::Conflict;
    }
    instance->dispatched = true;
    if (instance->info.stopRequested) {
        return Status::Cancelled;
    }
    instance->work = work;
    instance->result.firstError = Deliver(*instance);
    if (instance->result.firstError != Status::Ok) {
        return instance->result.firstError;
    }
    if (instance->info.stopRequested) {
        return Status::Cancelled;
    }
    if (work.game) {
        instance->result.entered = true;
        CallbackScope scope(*instance);
        instance->inGame = true;
        instance->result.firstError = Synchronous(work.game(work.context, instance->frame));
        instance->inGame = false;
        if (instance->result.firstError != Status::Ok) {
            RecordFrameError(*instance, FailurePoint::Game, instance->result.firstError);
        }
    }
    return instance->result.firstError;
}

Status EndFrame(RuntimeToken runtime, FrameToken token, FrameReport& report) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveFrame(runtime, token, instance);
    if (status != Status::Ok) {
        return status;
    }
    FrameReport& result = instance->result;
    if (instance->info.stopRequested) {
        if (result.firstError == Status::Ok) {
            result.firstError = Status::Cancelled;
        }
    } else if (instance->work.submit) {
        CallbackScope scope(*instance);
        result.firstError = Synchronous(instance->work.submit(instance->work.context, token));
        result.submitted = result.firstError == Status::Ok;
        if (!result.submitted) {
            RecordFrameError(*instance, FailurePoint::Submit, result.firstError);
        }
    }
    instance->input.Finish(token, instance->info.stopRequested ? InputResult::Cancelled : InputResult::Ignored);
    instance->work = {};
    instance->info.state = instance->info.stopRequested ? RuntimeState::Stopping : RuntimeState::Ready;
    result.closed = true;
    report = result;
    return result.firstError;
}

Status RunHeadlessFrame(RuntimeToken runtime, FrameOpportunity opportunity, FrameWork work,
                        FrameReport& report) noexcept {
    report = {};
    if (work.submit) {
        return Status::Unsupported;
    }
    FrameToken token{};
    const Status opened = BeginFrame(runtime, opportunity, token);
    if (opened != Status::Ok) {
        return opened;
    }
    const Status dispatched = DispatchFrame(runtime, token, work);
    const Status closed = EndFrame(runtime, token, report);
    return dispatched != Status::Ok ? dispatched : closed;
}

namespace {
Status ResolveIdle(RuntimeToken runtime, Instance*& instance) noexcept {
    const Status status = Resolve(runtime, instance);
    if (status != Status::Ok) {
        return status;
    }
    return instance->info.state == RuntimeState::Ready ? Status::Ok : Status::Conflict;
}

Status ResolveRequests(RuntimeToken runtime, Instance*& instance) noexcept {
    const Status status = Resolve(runtime, instance, true);
    if (status != Status::Ok) {
        return status;
    }
    if (instance->inSettle || (instance->inCallback && !instance->inGame && !instance->inDelivery)) {
        return Status::Reentrant;
    }
    if (instance->info.stopRequested) {
        return Status::Cancelled;
    }
    const RuntimeState state = instance->info.state;
    return state == RuntimeState::Ready || state == RuntimeState::InFrame ? Status::Ok : Status::Conflict;
}
} // namespace

Status SetFocus(RuntimeToken runtime, bool focused) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveIdle(runtime, instance);
    if (status != Status::Ok) {
        return status;
    }
    InputState& state = instance->input.state;
    if (!focused) {
        instance->input.LoseFocus(runtime);
    } else if (state.suspended) {
        return Status::Unavailable;
    } else if (state.generation == UINT64_MAX) {
        return Status::Capacity;
    } else {
        // A host can pause frame opportunities on focus loss without a
        // suspension. The first focus and duplicate notifications are not
        // recoveries. Only an accepted BeginFrame consumes the pending reset.
        if (!state.focused && state.generation > 1) {
            instance->input.resetClock = true;
        }
        state.focused = true;
    }
    return Status::Ok;
}

Status SetSuspended(RuntimeToken runtime, bool suspended) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveIdle(runtime, instance);
    if (status != Status::Ok) {
        return status;
    }
    InputState& state = instance->input.state;
    if (state.suspended != suspended) {
        state.suspended = suspended;
        if (suspended) {
            instance->input.LoseFocus(runtime);
        } else {
            instance->input.resetClock = true;
        }
    }
    return Status::Ok;
}

Status QueryInput(RuntimeToken runtime, InputState& out) noexcept {
    Instance* instance = nullptr;
    const Status status = Resolve(runtime, instance, true);
    out = status == Status::Ok ? instance->input.state : InputState{};
    return status;
}

Status QueueInput(RuntimeToken runtime, InputEdge edge, uint64_t& serial) noexcept {
    serial = 0;
    Instance* instance = nullptr;
    const Status status = ResolveIdle(runtime, instance);
    return status == Status::Ok ? instance->input.Push(edge, serial) : status;
}

namespace runtime_detail {
// A single auxiliary key source has a shorter lifetime than the host.
// Provenance is internal, independent of the public InputEdge::injected flag.
Status QueueAuxiliaryKey(RuntimeToken runtime, InputEdge edge, uint64_t& serial) noexcept {
    serial = 0;
    Instance* instance = nullptr;
    const Status status = ResolveIdle(runtime, instance);
    return status == Status::Ok ? instance->input.Push(edge, serial, true) : status;
}

Status CancelAuxiliaryKeys(RuntimeToken runtime, InputReceipt (&out)[kInputCapacity], uint32_t& used) noexcept {
    used = 0;
    Instance* instance = nullptr;
    const Status status = Resolve(runtime, instance, true);
    if (status != Status::Ok) {
        return status;
    }
    if (instance->info.state == RuntimeState::InFrame) {
        return Status::Reentrant;
    }
    instance->input.CancelAuxiliaryKeys(runtime, out, used);
    return Status::Ok;
}
} // namespace runtime_detail

Status TakeInputReceipt(RuntimeToken runtime, InputReceipt& out) noexcept {
    out = {};
    Instance* instance = nullptr;
    const Status status = Resolve(runtime, instance);
    return status == Status::Ok ? instance->input.Pop(out) : status;
}

Status RouteInput(FrameToken token, InputRoute route) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveFrame(token.runtime, token, instance, false);
    if (status != Status::Ok) {
        return status;
    }
    if (instance->routing || instance->inSettle || callbackDepth > 1) {
        return Status::Reentrant;
    }
    runtime_detail::InputQueue& input = instance->input;
    if (!instance->inGame || input.routed) {
        return Status::Conflict;
    }
    input.routed = true;
    instance->routing = true;
    while (input.next < input.count && !instance->info.stopRequested) {
        const InputEdge& edge = input.edges[input.next];
        if (route.ui && route.ui(route.context, edge)) {
            input.Record(token, InputResult::Ui);
        } else if (instance->info.stopRequested) {
            break;
        } else if (route.game) {
            route.game(route.context, edge);
            input.Record(token, InputResult::Game);
        } else {
            input.Record(token, InputResult::Ignored);
        }
    }
    instance->routing = false;
    return instance->info.stopRequested ? Status::Cancelled : Status::Ok;
}

Status BeginRequest(RuntimeToken runtime, CompletionSink sink, RequestToken& out) noexcept {
    out = {};
    Instance* instance = nullptr;
    const Status status = ResolveRequests(runtime, instance);
    if (status != Status::Ok) {
        return status;
    }
    if (!sink.deliver || !sink.settle) {
        return Status::Invalid;
    }
    return Inbox(*instance).Allocate(runtime, sink, out);
}

Status CancelRequest(RequestToken request) noexcept {
    Instance* instance = nullptr;
    const Status status = ResolveRequests(request.runtime, instance);
    if (status != Status::Ok && status != Status::Cancelled) {
        return status;
    }
    Message message{};
    const Status removed = Inbox(*instance).Remove(request, message);
    if (removed != Status::Ok) {
        return removed;
    }
    Settle(*instance, message, Status::Cancelled);
    return Status::Ok;
}

Status PostCompletion(RequestToken request, uint64_t value) noexcept {
    const uint32_t id = request.runtime.id;
    if (!id || id > kRuntimeCapacity || !request.serial || !request.runtime.generation) {
        return Status::Stale;
    }
    return Mailbox::For(id).Post(request, value);
}

} // namespace nova
