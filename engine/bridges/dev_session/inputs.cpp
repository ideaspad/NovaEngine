#include "trace_internal.hpp"

namespace nova::trace::detail {
namespace {
// QueueInput numbers both host and injected edges on the same Runtime. Keep
// the owning generation even before delivery, when there is no frame id.
bool SameRuntime(RuntimeToken runtime, const Inputs& inputs) noexcept {
    return !inputs.count || inputs.pending[0].receipt.frame.runtime == runtime;
}
} // namespace

Status Inject(RuntimeToken runtime, Inputs& inputs, const Request& request, Reply& reply) noexcept {
    // v2 exposes key edges only. Pointer capture still follows the host's
    // ordinary route and must never be encoded as a client key event.
    if (request.op != Op::Inject || !request.session || !request.seq || !request.input.generation ||
        (request.input.kind != InputKind::Press && request.input.kind != InputKind::Release)) {
        return Status::Invalid;
    }
    if (!SameRuntime(runtime, inputs)) {
        return Status::Stale;
    }
    // Reserve both outputs before committing an edge to the real input queue.
    if (inputs.count >= kInputCapacity || reply.inputCount >= kInputCapacity) {
        return Status::Capacity;
    }
    InputEdge edge = request.input;
    edge.injected = true;
    uint64_t serial = 0;
    const Status status = QueueInput(runtime, edge, serial);
    if (status != Status::Ok) {
        return status;
    }
    const Delivery accepted{request.session, request.seq, edge, {serial, {runtime, 0}}, true};
    inputs.pending[inputs.count++] = accepted;
    reply.input[reply.inputCount++] = accepted;
    return Status::Ok;
}

Status Collect(RuntimeToken runtime, Inputs& inputs, Reply& reply) noexcept {
    if (!SameRuntime(runtime, inputs)) {
        return Status::Stale;
    }
    uint32_t retired = 0;
    Status result = Status::Ok;
    while (reply.inputCount < kInputCapacity) {
        InputReceipt receipt{};
        const Status status = TakeInputReceipt(runtime, receipt);
        if (status == Status::Pending) {
            break;
        }
        if (status != Status::Ok) {
            result = status;
            break;
        }
        // Both sequences are ordered, but ordinary host edges can occur
        // anywhere in between. Never assign an unmatched receipt to a client.
        while (retired < inputs.count && inputs.pending[retired].receipt.serial < receipt.serial) {
            // Another consumer drained an expected receipt. Report the gap
            // while retaining the actual results of later inputs.
            result = Status::Failed;
            ++retired;
        }
        Delivery delivery{};
        if (retired < inputs.count && inputs.pending[retired].receipt.serial == receipt.serial) {
            delivery = inputs.pending[retired++];
            delivery.queued = false;
        }
        delivery.receipt = receipt;
        reply.input[reply.inputCount++] = delivery;
    }
    if (retired) {
        inputs.count -= retired;
        for (uint32_t i = 0; i < inputs.count; ++i) {
            inputs.pending[i] = inputs.pending[i + retired];
        }
        for (uint32_t i = inputs.count; i < inputs.count + retired; ++i) {
            inputs.pending[i] = {};
        }
    }
    return result;
}

Status CancelInputs(RuntimeToken runtime, Inputs& inputs, Reply& reply) noexcept {
    if (!SameRuntime(runtime, inputs)) {
        return Status::Stale;
    }
    RuntimeInfo info{};
    const Status status = QueryRuntime(runtime, info);
    if (status != Status::Ok) {
        return status;
    }
    // AdvanceStop owns focus loss and cancellation after a stop. A frame can
    // already have produced receipts before the first shutdown pump.
    if (info.state == RuntimeState::Stopping || info.state == RuntimeState::Stopped) {
        return Collect(runtime, inputs, reply);
    }
    InputState state{};
    const Status queried = QueryInput(runtime, state);
    if (queried != Status::Ok) {
        return queried;
    }
    // Only the departing controller uses this path. Pending releases also
    // need cancellation, even when the pressed and captured masks are zero.
    if (!state.focused || (!inputs.count && !state.pressed && !state.captured)) {
        return Collect(runtime, inputs, reply);
    }
    const Status lost = SetFocus(runtime, false);
    if (lost != Status::Ok) {
        return lost;
    }
    const Status collected = Collect(runtime, inputs, reply);
    const Status restored = SetFocus(runtime, true);
    return collected == Status::Ok ? restored : collected;
}
} // namespace nova::trace::detail
