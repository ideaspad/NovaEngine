#pragma once

#include <nova/frame.hpp>

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
#include <mutex>
#endif

namespace nova::runtime_detail {

// Host input is writable only between frames. No buffer swap or additional
// allocation at BeginFrame. Each successful enqueue also reserves its receipt.
struct InputQueue {
    // Keep unused slots in zero-initialized storage. The runtime assigns
    // generation one at creation, not in the static WebAssembly data image.
    InputState state{0};
    InputEdge edges[kInputCapacity]{};
    InputReceipt receipts[kInputCapacity]{};
    uint64_t edgeIds[kInputCapacity]{};
    bool auxiliaryEdges[kInputCapacity]{};
    bool auxiliaryReceipts[kInputCapacity]{};
    uint64_t hostPressed = 0;
    uint64_t auxiliaryPressed = 0;
    uint64_t serial = 0;
    uint32_t count = 0;
    uint32_t next = 0;
    uint32_t head = 0;
    uint32_t size = 0;
    bool routed = false;
    bool resetClock = false;

    Status Push(InputEdge edge, uint64_t& out, bool auxiliary = false) noexcept {
        if (!state.focused || state.suspended) {
            return Status::Unavailable;
        }
        if (edge.generation != state.generation) {
            return Status::Stale;
        }
        if (edge.code >= 64 || edge.kind > InputKind::Uncapture || (auxiliary && edge.kind > InputKind::Release)) {
            return Status::Invalid;
        }
        if (size + count >= kInputCapacity || serial == UINT64_MAX) {
            return Status::Capacity;
        }
        const uint64_t bit = uint64_t{1} << edge.code;
        uint64_t& pressed = auxiliary ? auxiliaryPressed : hostPressed;
        switch (edge.kind) {
            case InputKind::Press: pressed |= bit; break;
            case InputKind::Release: pressed &= ~bit; break;
            case InputKind::Capture: state.captured |= bit; break;
            case InputKind::Uncapture: state.captured &= ~bit; break;
        }
        state.pressed = hostPressed | auxiliaryPressed;
        out = ++serial;
        edgeIds[count] = out;
        auxiliaryEdges[count] = auxiliary;
        edges[count++] = edge;
        return Status::Ok;
    }

    void Record(FrameToken frame, InputResult result) noexcept {
        const uint32_t at = (head + size) % kInputCapacity;
        receipts[at] = {edgeIds[next], frame, result};
        auxiliaryReceipts[at] = auxiliaryEdges[next];
        ++size;
        ++next;
    }

    // Between frames only. Return completed and cancelled auxiliary keys in
    // serial order. Preserve both host queues, including their original ids.
    // The combined queue budget bounds the output by kInputCapacity.
    void CancelAuxiliaryKeys(RuntimeToken runtime, InputReceipt* out, uint32_t& used) noexcept {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t at = (head + i) % kInputCapacity;
            if (auxiliaryReceipts[at]) {
                out[used++] = receipts[at];
            } else {
                const uint32_t to = (head + kept++) % kInputCapacity;
                receipts[to] = receipts[at];
                auxiliaryReceipts[to] = false;
            }
        }
        size = kept;
        kept = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (auxiliaryEdges[i]) {
                out[used++] = {edgeIds[i], {runtime, 0}, InputResult::Cancelled};
            } else {
                edges[kept] = edges[i];
                edgeIds[kept] = edgeIds[i];
                auxiliaryEdges[kept++] = false;
            }
        }
        count = kept;
        auxiliaryPressed = 0;
        state.pressed = hostPressed;
    }

    void Finish(FrameToken frame, InputResult result) noexcept {
        while (next < count) {
            Record(frame, result);
        }
        count = 0;
        next = 0;
        routed = false;
    }

    void LoseFocus(RuntimeToken runtime) noexcept {
        if (state.focused) {
            state.focused = false;
            // Never wrap. A retired focus generation cannot be reacquired.
            if (state.generation < UINT64_MAX) {
                ++state.generation;
            }
        }
        hostPressed = 0;
        auxiliaryPressed = 0;
        state.pressed = 0;
        state.captured = 0;
        Finish({runtime, 0}, InputResult::Cancelled);
    }

    Status Pop(InputReceipt& out) noexcept {
        if (!size) {
            return Status::Pending;
        }
        out = receipts[head];
        head = (head + 1) % kInputCapacity;
        --size;
        return Status::Ok;
    }
};

struct Message {
    RequestToken request{};
    CompletionSink sink{};
    uint64_t value = 0;
    uint64_t posted = 0;
};

// The mailbox outlives the instance. No worker reads Instance or follows user
// pointers. All record changes, including slot reuse, are serialized by this
// short critical section. User code runs only on copies, outside the lock.
// Single-threaded WebAssembly has no concurrent producer.
class Mailbox {
    // A non-zero platform mutex initializer must not force all message
    // storage into the file's data section. Only For() can supply a mailbox,
    // so every instance maps to the same index in both arrays.
    static Mailbox entries_[kRuntimeCapacity];
    Mailbox() noexcept = default;
    Mailbox(const Mailbox&) = delete;
    Mailbox& operator=(const Mailbox&) = delete;
    class Guard {
    public:
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
        explicit Guard(Mailbox& box) noexcept : lock_(locks_[&box - entries_]) { lock_.lock(); }
        ~Guard() { lock_.unlock(); }
    private:
        inline static std::mutex locks_[kRuntimeCapacity]{};
        std::mutex& lock_;
#else
        explicit Guard(Mailbox&) noexcept {}
#endif
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
    };
    Message records_[kRequestCapacity]{};
    uint64_t serial_ = 0;
    uint64_t posted_ = 0;
    bool closed_ = false;

    Message* Find(RequestToken request) noexcept {
        for (Message& record : records_) {
            if (record.request == request) {
                return &record;
            }
        }
        return nullptr;
    }

public:
    static Mailbox& For(uint32_t id) noexcept { return entries_[id - 1]; }

    // Called after the previous lifetime was drained, even for an empty host.
    void Open() noexcept {
        Guard guard(*this);
        serial_ = 0;
        posted_ = 0;
        closed_ = false;
    }

    void Close() noexcept {
        Guard guard(*this);
        closed_ = true;
    }

    Status Allocate(RuntimeToken runtime, CompletionSink sink, RequestToken& out) noexcept {
        Guard guard(*this);
        if (closed_) {
            return Status::Cancelled;
        }
        if (serial_ != UINT64_MAX) {
            for (Message& record : records_) {
                if (!record.request.serial) {
                    out = {runtime, ++serial_};
                    record = {out, sink};
                    return Status::Ok;
                }
            }
        }
        return Status::Capacity;
    }

    Status Post(RequestToken request, uint64_t value) noexcept {
        Guard guard(*this);
        Message* message = Find(request);
        if (!message) {
            return Status::Stale;
        }
        if (closed_) {
            return Status::Cancelled;
        }
        if (message->posted) {
            return Status::Conflict;
        }
        message->value = value;
        message->posted = ++posted_; // At most one post per allocated serial.
        return Status::Ok;
    }

    uint64_t Cutoff() noexcept {
        Guard guard(*this);
        return posted_;
    }

    Status Remove(RequestToken request, Message& out) noexcept {
        Guard guard(*this);
        Message* message = Find(request);
        if (!message) {
            return Status::Stale;
        }
        if (closed_) {
            // Shutdown owns settlement until the next owner-thread pump.
            return Status::Cancelled;
        }
        out = *message;
        *message = {};
        return Status::Ok;
    }

    // A closed mailbox drains every request, including those never posted.
    bool Take(uint64_t cutoff, Message& out) noexcept {
        Guard guard(*this);
        Message* first = nullptr;
        for (Message& record : records_) {
            if (closed_ && record.request.serial) {
                first = &record;
                break;
            }
            if (record.posted && record.posted <= cutoff && (!first || record.posted < first->posted)) {
                first = &record;
            }
        }
        if (!first) {
            return false;
        }
        out = *first;
        *first = {};
        return true;
    }
};

inline constinit Mailbox Mailbox::entries_[kRuntimeCapacity]{};

} // namespace nova::runtime_detail
