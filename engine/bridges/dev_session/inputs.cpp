#include "trace_internal.hpp"

// Private Runtime entry points. Only a controller may own the auxiliary key
// source. A public QueueInput from the host always belongs to the host.
namespace nova::runtime_detail {
Status QueueAuxiliaryKey(RuntimeToken, InputEdge, uint64_t&) noexcept;
Status CancelAuxiliaryKeys(RuntimeToken, InputReceipt (&)[kInputCapacity], uint32_t&) noexcept;
} // namespace nova::runtime_detail

namespace nova::trace::detail {
namespace {
// The Runtime numbers host and injected edges together. Keep
// the owning generation even before delivery, when there is no frame id.
bool SameRuntime(RuntimeToken runtime, const Inputs& inputs) noexcept {
    return !inputs.count || inputs.pending[0].receipt.frame.runtime == runtime;
}

// Both sequences are ordered, but ordinary host edges can occur anywhere
// in between. Report gaps without assigning an unmatched receipt to a client.
void Append(const Inputs& inputs, uint32_t& retired, const InputReceipt& receipt, Reply& reply, Status& result) noexcept {
    while (retired < inputs.count && inputs.pending[retired].receipt.serial < receipt.serial) {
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
    const Status status = runtime_detail::QueueAuxiliaryKey(runtime, edge, serial);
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
        Append(inputs, retired, receipt, reply, result);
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
    InputReceipt receipts[kInputCapacity]{};
    uint32_t count = 0;
    const Status status = runtime_detail::CancelAuxiliaryKeys(runtime, receipts, count);
    if (status != Status::Ok) {
        return status;
    }
    // Detach has its own empty reply. Do not drain the host's receipts on EOF.
    uint32_t retired = 0;
    Status result = Status::Ok;
    for (uint32_t i = 0; i < count && reply.inputCount < kInputCapacity; ++i) {
        Append(inputs, retired, receipts[i], reply, result);
    }
    if (retired != inputs.count || retired != count) {
        result = Status::Failed;
    }
    inputs = {};
    return result;
}
} // namespace nova::trace::detail
